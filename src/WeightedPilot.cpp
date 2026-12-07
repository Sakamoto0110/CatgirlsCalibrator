#include "WeightedPilot.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <ranges>

namespace explorer {
namespace {
using Json = EngineJson;
constexpr std::array Temperatures{"low", "normal", "high", "chaos"};

Json Run(const EngineCatalog& catalog, bool sample, const WeightedCase& item,
         const Json& request) {
#if defined(CGE_SCENE_WEIGHTED_RANK) && defined(CGE_SCENE_WEIGHTED_SAMPLE)
    return catalog.Scene(sample ? CGE_SCENE_WEIGHTED_SAMPLE : CGE_SCENE_WEIGHTED_RANK,
                         item.draft.dump(), request.dump());
#else
    throw std::runtime_error("The selected CatgirlGraphEngine SDK does not expose weighted selection");
#endif
}

Json Alternatives(const Json& recordedResult) {
    auto alternatives = Json::array();
    for (const auto& row : recordedResult.at("candidates"))
        alternatives.push_back({{"id", row.at("id")}, {"assignments", row.at("assignments")}});
    return alternatives;
}

void MaterializeSelection(Json& draft, const Graph& graph, const Json& assignment) {
    const auto& ownerId = assignment.at("owner").get_ref<const std::string&>();
    auto& owner = ownerId == "$scene" ? draft.at("scene") : draft.at("characters").at(ownerId);
    const auto axis = graph.ids.at(assignment.at("axis").get_ref<const std::string&>());
    const auto dimension = std::ranges::find(graph.dimensions, axis, &Dimension::axis);
    if (dimension == graph.dimensions.end()) throw std::logic_error("Missing native assignment axis");
    const auto& name = dimension->name;
    const auto& value = assignment.at("value");
    const auto sourceValue = [&]() -> Json {
        const auto& node = graph.At(graph.ids.at(value.get_ref<const std::string&>()));
        return node.sourceId.empty() ? node.value : node.sourceId;
    };
    if (name.starts_with("catalog.")) {
        owner["attributes"][name.substr(8)] = sourceValue();
    } else if (name == "prefabs.selection") {
        owner["pose"]["prefabId"] = sourceValue();
    } else if (name == "scene.action" || name == "scene.action2") {
        const auto key = name == "scene.action" ? "actionId" : "action2Id";
        if (!value.is_null()) owner["action"][key] = sourceValue();
        else if (auto action = owner.find("action"); action != owner.end()) action->erase(key);
    } else throw std::logic_error("Unexpected native assignment axis: " + name);
}

Json PackSamples(Json result) {
    auto& draws = result.at("sampling").at("draws");
    std::map<std::string, std::size_t> counts;
    auto ids = Json::array();
    for (const auto& draw : draws) {
        if (draw.at("seed") != ids.size()) throw std::runtime_error("Native draws are out of seed order");
        const auto& id = draw.at("id").get_ref<const std::string&>();
        ++counts[id];
        ids.push_back(id);
    }
    result["sampling"].erase("draws");
    result["sampling"]["drawIds"] = std::move(ids);
    result["sampling"]["counts"] = std::move(counts);
    return result;
}
}  // namespace

std::vector<WeightedCase> LoadWeightedPilot(const std::filesystem::path& file) {
    if (std::filesystem::file_size(file) > 16 * 1024 * 1024)
        throw std::invalid_argument("Weighted pilot input is over 16 MiB");
    const auto source = Json::parse(ReadEngineInput(file));
    const auto& fixture = source.at("fixture");
    const auto& draft = fixture.at("draft");
    const auto& request = fixture.at("request");
    std::vector<WeightedCase> cases{{"formats", "Two formats", draft, request}};
    const auto add = [&](std::string id, std::string label, Json input, const Json& recorded) {
        auto options = request;
        options["alternatives"] = Alternatives(recorded);
        cases.push_back({std::move(id), std::move(label), std::move(input), std::move(options)});
    };
    if (const auto combinations = source.find("exhaustiveOracle"); combinations != source.end()) {
        add("camera-conflicts", "Format, reading and camera", draft, *combinations);
        // The isolated reading pool varies only the action on the portrait input.
        auto pool = Json::array();
        for (const auto& row : combinations->at("candidates")) {
            if (row.at("id") != "portrait.plain.full" && row.at("id") != "portrait.read.full") continue;
            for (const auto& assignment : row.at("assignments"))
                if (assignment.at("axis") == "scene25#/k:actions")
                    pool.push_back({{"id", assignment.at("value").is_null() ? "plain" : "reading"},
                                    {"assignments", Json::array({assignment})}});
        }
        if (pool.size() == 2) add("reading", "Reading with portrait", draft, {{"candidates", pool}});
    }
    if (const auto controls = source.find("controls"); controls != source.end()) {
        for (const auto name : {"portrait", "landscape"}) {
            const auto id = std::string("locked-") + name;
            const auto control = controls->find(id);
            if (control == controls->end()) continue;
            auto locked = draft;
            const auto& candidates = control->at("candidates");
            const auto keep = std::ranges::find_if(candidates, [&](const Json& row) { return row.at("id") == name; });
            if (keep == candidates.end()) throw std::invalid_argument("Missing locked format in pilot");
            locked["scene"]["attributes"]["format"] = keep->at("assignments").front().at("value");
            locked["scene"]["locks"] = Json::array({name == std::string_view("portrait") ? "format" : "attributes.format"});
            add(id, std::string("Locked ") + name, std::move(locked), *control);
        }
        if (const auto control = controls->find("occupiedHands"); control != controls->end()) {
            auto occupied = draft;
            const auto& actor = occupied.at("activeCharacterIds").front().get_ref<const std::string&>();
            occupied["characters"][actor]["pose"]["prefabId"] = "brucos";
            add("occupied-hands", "Occupied hands", std::move(occupied), *control);
            if (const auto blocked = controls->find("allBlocked"); blocked != controls->end())
                add("all-blocked", "Occupied hands, reading required", cases.back().draft, *blocked);
        }
    }
    return cases;
}

EngineJson ReplayWeightedPilot(const EngineCatalog& catalog, const std::vector<WeightedCase>& cases) {
    auto output = Json::object();
    auto seeds = Json::array();
    for (unsigned seed = 0; seed < 32768; ++seed) seeds.push_back(seed);
    constexpr std::array<std::uint64_t, 5> probes{0, 1, 20261206, UINT64_MAX, 20261206};
    for (const auto& item : cases) {
        auto& row = output[item.id];
        row = {{"draft", item.draft}, {"request", item.request},
               {"effectiveInput", catalog.Scene(CGE_SCENE_EVALUATE, item.draft.dump())},
               {"rank", Run(catalog, false, item, item.request)}};
        const bool fullRange = item.id == "formats" || item.id == "reading";
        for (const auto mode : Temperatures) {
            auto request = item.request;
            request["temperature"] = mode;
            request["seeds"] = probes;
            row["probes"][mode] = Run(catalog, true, item, request);
            if (fullRange) {
                request["seeds"] = seeds;
                row["range"][mode] = PackSamples(Run(catalog, true, item, request));
            }
        }
    }
    const auto& input = cases.front();
    auto neutral = input.request;
    neutral.erase("preferences");
    neutral.erase("preferenceRevision");
    output["neutral"] = {{"request", neutral}, {"rank", Run(catalog, false, input, neutral)}};
    return {{"schemaVersion", "catgirl.explorer-weighted-replay/1"},
            {"seedRange", {0, seeds.size() - 1}}, {"cases", std::move(output)}};
}

std::optional<std::size_t> WeightedGraphEdge(const Graph& graph, const EngineJson& contribution) {
    const auto from = graph.ids.at(contribution.at("from").get_ref<const std::string&>());
    const auto to = graph.ids.at(contribution.at("to").get_ref<const std::string&>());
    std::optional<std::size_t> match;
    for (const auto index : graph.At(from).relations) {
        const auto& edge = graph.edges[index];
        if (edge.from != from || edge.to != to || !edge.directed || edge.type == "contains") continue;
        if (match) return std::nullopt;
        match = index;
    }
    return match;
}

WeightedInspection::WeightedInspection(const EngineCatalog& catalog, const Graph& graph,
                                       std::vector<WeightedCase> cases)
    : catalog_(catalog), graph_(graph), cases_(std::move(cases)) {
    ChooseCase(0);
}

void WeightedInspection::ChooseCase(std::size_t index) {
    const auto& item = cases_.at(index);
    result_ = Run(catalog_, false, item, item.request);
    case_ = index;
    candidate_.reset();
    contribution_.reset();
    evaluation_ = nullptr;
    ++revision_;
}

void WeightedInspection::ChooseCandidate(std::optional<std::size_t> index) {
    candidate_ = index;
    contribution_.reset();
    evaluation_ = nullptr;
    if (const auto* candidate = Candidate(); !candidate || candidate->at("status") == "eligible") {
        auto draft = Case().draft;
        if (candidate)
            for (const auto& assignment : candidate->at("assignments"))
                MaterializeSelection(draft, graph_, assignment);
        evaluation_ = catalog_.Scene(CGE_SCENE_EVALUATE, draft.dump());
    }
    ++revision_;
}

void WeightedInspection::ChooseContribution(std::size_t index) {
    contribution_ = index == contribution_ ? std::nullopt : std::optional(index);
    ++revision_;
}

const EngineJson* WeightedInspection::Candidate() const {
    return candidate_ ? &result_.at("candidates").at(*candidate_) : nullptr;
}

const EngineJson* WeightedInspection::Contribution() const {
    return contribution_ ? &Candidate()->at("breakdown").at("contributions").at(*contribution_) : nullptr;
}
}  // namespace explorer
