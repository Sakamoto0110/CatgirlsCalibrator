#include "DrawSimulation.hpp"

#include <algorithm>
#include <charconv>
#include <map>
#include <set>
#include <tuple>

namespace explorer {
namespace {
using Json = EngineJson;
constexpr std::string_view SceneOwner = "$scene";

const std::string& Text(const Json& row, const char* key) {
    return row.at(key).get_ref<const std::string&>();
}

// A blocked alternative carries no score breakdown. Keep only pair-probe
// restrictions that also occurred on the same owner and field in the draw.
Json SharedRestrictions(const Json& probe, const Json& alternative) {
    auto reasons = Json::array();
    if (probe.at("status") != "blocked") return reasons;
    for (const auto& reason : probe.at("reasons")) {
        if (reason.at("state") != "conflict" && reason.at("state") != "inapplicable") continue;
        if (std::ranges::any_of(alternative.at("reasons"), [&](const auto& other) {
            return reason.at("state") == other.at("state") && reason.at("owner") == other.at("owner") &&
                reason.at("field") == other.at("field");
        })) reasons.push_back(reason);
    }
    return reasons;
}
}  // namespace

DrawSimulation::DrawSimulation(const EngineCatalog& catalog, const Graph& graph, std::string draft,
                               const Json& fieldScopes, const Connections* preferences)
    : catalog_(catalog), graph_(graph), preferences_(preferences), draft_(std::move(draft)),
      actors_(Json::parse(draft_).at("activeCharacterIds").get<std::vector<std::string>>()),
      preferenceEpoch_(preferences ? preferences->PreferencesEpoch() : 0) {
    for (const auto& dimension : graph.dimensions) {
        if (dimension.multiple) continue;
        const bool optional = dimension.name == "scene.action" || dimension.name == "scene.action2";
        const auto scope = dimension.name.starts_with("catalog.") ?
            fieldScopes.value(dimension.name.substr(8), std::string{}) :
            optional || dimension.name == "prefabs.selection" ? "character" : "";
        if (dimension.choices.empty() && !optional) continue;
        if (scope == "scene") domains_.push_back({&dimension, std::string(SceneOwner), optional});
        else if (scope == "character") {
            for (const auto& actor : actors_) domains_.push_back({&dimension, actor, optional});
        }
    }
    std::ranges::stable_sort(domains_, {}, [](const DrawDomain& domain) {
        return std::tuple{domain.owner != SceneOwner, domain.dimension->name != "catalog.format",
                          domain.dimension->name, domain.owner};
    });
}

void DrawSimulation::Clear() {
    result_ = nullptr;
    links_.clear();
    feedback_.clear();
    alternative_ = connection_ = NoItem;
    showUnevaluated_ = showAlternatives_ = false;
    ++overlayRevision_;
}

void DrawSimulation::SyncPreferences() {
    if (!preferences_ || preferenceEpoch_ == preferences_->PreferencesEpoch()) return;
    preferenceEpoch_ = preferences_->PreferencesEpoch();
    const bool hadResult = HasResult();
    Clear();
    if (hadResult) feedback_ = "Preferences changed. Run the draw again.";
    ++revision_;
}

void DrawSimulation::Apply(Action action) {
    switch (action.kind) {
    case ActionKind::DrawRun: Run(); break;
    case ActionKind::DrawClear: Clear(); break;
    case ActionKind::DrawDomains: chooseDomain_ = !chooseDomain_; break;
    case ActionKind::DrawDomain:
        if (action.index != domain_) { domain_ = action.index; Clear(); }
        chooseDomain_ = false;
        break;
    case ActionKind::DrawTemperature:
        temperature_ = (temperature_ + 1) % Temperatures.size();
        Clear();
        break;
    case ActionKind::DrawSeed:
        if (editingSeed_) return;
        savedSeed_ = seed_;
        editingSeed_ = true;
        break;
    case ActionKind::DrawUnevaluated:
        showUnevaluated_ = !showUnevaluated_;
        connection_ = NoItem;
        ++overlayRevision_;
        break;
    case ActionKind::DrawAlternatives:
        showAlternatives_ = !showAlternatives_;
        alternative_ = connection_ = NoItem;
        break;
    case ActionKind::DrawAlternative: alternative_ = action.index; connection_ = NoItem; break;
    case ActionKind::DrawConnection: connection_ = action.index; break;
    default: return;
    }
    ++revision_;
}

void DrawSimulation::EditSeed(std::u32string_view text, bool erase, bool clear, bool finish, bool cancel) {
    if (!editingSeed_ || (text.empty() && !erase && !clear && !finish && !cancel)) return;
    if (clear) seed_.clear();
    if (erase && !seed_.empty()) seed_.pop_back();
    for (const auto code : text) {
        if (code >= U'0' && code <= U'9' && seed_.size() < 21) seed_.push_back(static_cast<char>(code));
    }
    if (finish || cancel) {
        if (cancel) seed_ = savedSeed_;
        if (seed_ != savedSeed_) Clear();
        editingSeed_ = false;
    }
    ++revision_;
}

void DrawSimulation::Run() {
    SyncPreferences();
    Clear();
    chooseDomain_ = false;
#ifdef CGE_SCENE_WEIGHTED_SAMPLE
    try {
        if (domains_.empty()) throw std::runtime_error("The active scene has no supported draw domain.");
        const auto& domain = domains_.at(domain_);
        if (domain.Size() > MaxChoices)
            throw std::runtime_error("This field has more than 64 choices. Select a smaller domain.");
        if (preferences_ && (preferences_->ReadOnly() || preferences_->ReloadRequired()))
            throw std::runtime_error("Reload valid saved preferences in Calibrate before drawing.");
        std::uint64_t seed = 0;
        const auto end = seed_.data() + seed_.size();
        const auto parsed = std::from_chars(seed_.data(), end, seed);
        if (seed_.size() > 20 || parsed.ec != std::errc{} || parsed.ptr != end)
            throw std::runtime_error("Enter a seed between 0 and 18446744073709551615.");

        auto alternatives = Json::array();
        const auto& axis = graph_.At(domain.dimension->axis).id;
        for (std::size_t i = 0; i < domain.Size(); ++i) {
            const auto value = i < domain.dimension->choices.size() ? Json(graph_.At(domain.dimension->choices[i]).id) : Json{};
            // The Engine sorts by ID before sampling. A fixed width preserves catalog order.
            auto id = (i < 10 ? "choice-0" : "choice-") + std::to_string(i);
            alternatives.push_back({{"id", std::move(id)}, {"assignments", Json::array({
                {{"owner", domain.owner}, {"axis", axis}, {"value", value}}})}});
        }
        Json request = {{"alternatives", std::move(alternatives)}, {"seeds", Json::array({seed})},
                        {"temperature", Temperature()}};
        const Json empty;
        const auto& preferences = preferences_ ? preferences_->Preferences() : empty;
        if (!preferences.is_null()) {
            request["preferences"] = preferences;
            request["preferenceRevision"] = preferences.at("revision");
        }
        auto result = catalog_.Scene(CGE_SCENE_WEIGHTED_SAMPLE, draft_, request.dump());
        if (result.at("schemaVersion") != "catgirl.scene-weighted-selection/1")
            throw std::runtime_error("Unsupported weighted result from CatgirlEngine.");
        auto links = Inspect(result, preferences);
        result_ = std::move(result);
        links_ = std::move(links);
    } catch (const std::exception& failure) {
        feedback_ = failure.what();
    }
#else
    feedback_ = "This SDK does not support weighted sampling.";
#endif
}

std::vector<DrawConnection> DrawSimulation::Inspect(const Json& result, const Json& preferences) const {
    const auto& domain = domains_.at(domain_);
    const auto& alternatives = result.at("candidates");
    const auto& draws = result.at("sampling").at("draws");
    const Json chosen = draws.empty() ? Json{} : draws.front().at("id");
    using Key = std::tuple<Vertex, Vertex, std::string, std::string>;
    std::vector<DrawConnection> links;
    std::map<Key, std::size_t> index;
    const auto preference = [&](const Json& row, const std::string& fromOwner, const std::string& toOwner) -> DrawConnection& {
        const auto from = EngineVertex(graph_, row.at("from"));
        const auto to = EngineVertex(graph_, row.at("to"));
        const auto [entry, inserted] = index.try_emplace(Key{from, to, fromOwner, toOwner}, links.size());
        if (inserted) links.push_back({from, to, Text(row, "scope"), fromOwner, toOwner,
                                      row.at("weight").get<double>(), {}, {}});
        return links[entry->second];
    };
    const auto match = [](DrawConnection& link, std::size_t i, DrawConnectionState state, Json reasons = nullptr) {
        link.matches.push_back({i, state, std::move(reasons)});
        link.state = std::max(link.state, state);
    };
    std::map<Vertex, std::size_t> blocked;
    for (std::size_t i = 0; i < alternatives.size(); ++i) {
        const auto& row = alternatives[i];
        const auto& value = row.at("assignments").front().at("value");
        if (row.at("status") == "blocked" && !value.is_null()) blocked.emplace(EngineVertex(graph_, value), i);
        if (row.at("breakdown").is_null()) continue;
        for (const auto& contribution : row.at("breakdown").at("contributions")) {
            auto& link = preference(contribution, Text(contribution, "fromOwner"), Text(contribution, "toOwner"));
            match(link, i, row.at("id") == chosen ? DrawConnectionState::Chosen : DrawConnectionState::Eligible);
        }
    }

    const auto& choices = domain.dimension->choices;
    const std::set<Vertex> pool(choices.begin(), choices.end());
#ifdef CGE_SCENE_CONNECTIONS
    if (!preferences.is_null()) {
        std::set<std::pair<std::string, Vertex>> effective;
        if (!blocked.empty()) {
            const auto projection = catalog_.Scene(CGE_SCENE_EVALUATE, draft_);
            for (const auto& row : projection.at("fields")) {
                if (row.at("state") != "effective") continue;
                for (const auto& value : row.at("canonicalValues"))
                    effective.emplace(Text(row, "owner"), EngineVertex(graph_, value));
            }
        }
        const auto inspect = [&](const Json& row, const std::string& fromOwner, const std::string& toOwner) {
            const auto from = EngineVertex(graph_, row.at("from"));
            const auto to = EngineVertex(graph_, row.at("to"));
            const bool fromVaries = fromOwner == domain.owner && pool.contains(from);
            const bool toVaries = toOwner == domain.owner && pool.contains(to);
            if (!fromVaries && !toVaries) return;
            auto& link = preference(row, fromOwner, toOwner);
            const auto candidate = blocked.find(fromVaries ? from : to);
            if (candidate == blocked.end() || (fromVaries && toVaries) ||
                !effective.contains(fromVaries ? std::pair{toOwner, to} : std::pair{fromOwner, from})) return;

            // Probe the pair without score inputs. Preview evaluates the same Engine
            // restrictions and cannot write a preference or the active scene.
            auto proposal = row;
            proposal["direction"] = "directed";
            proposal["type"] = "preference";
            const auto probe = catalog_.Scene(CGE_SCENE_CONNECTIONS, draft_, Json{
                {"operation", "preview"}, {"owner", fromOwner}, {"expectedRevision", nullptr},
                {"link", std::move(proposal)}}.dump());
            auto reasons = SharedRestrictions(probe, alternatives[candidate->second]);
            if (!reasons.empty()) match(link, candidate->second, DrawConnectionState::Blocked, std::move(reasons));
        };
        const std::string scene(SceneOwner);
        for (const auto& row : preferences.at("edges")) {
            const auto& scope = Text(row, "scope");
            if (scope == "scene") inspect(row, scene, scene);
            else for (const auto& actor : actors_) inspect(row, actor, scope == "actor-scene" ? scene : actor);
        }
    }
#endif

    std::set<std::size_t> imported;
    for (const auto choice : choices) {
        for (const auto i : graph_.At(choice).relations) {
            const auto& edge = graph_.edges[i];
            if (edge.type != "contains" && imported.insert(i).second)
                links.push_back({edge.from, edge.to, {}, {}, {}, {}, i, {}});
        }
    }
    std::ranges::stable_sort(links, std::greater{}, &DrawConnection::state);
    return links;
}
}  // namespace explorer
