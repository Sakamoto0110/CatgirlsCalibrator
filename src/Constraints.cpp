#include "GraphEngine.hpp"

#include <algorithm>

namespace explorer {
std::string_view OptionStateName(OptionState state) {
    switch (state) {
    case OptionState::Available: return "Available";
    case OptionState::Blocked: return "Blocked";
    case OptionState::Inapplicable: return "Inapplicable";
    case OptionState::Unknown: return "Unknown";
    }
    return {};
}

std::string_view RuleRoleName(RuleRole role) {
    switch (role) {
    case RuleRole::Required: return "Requirement";
    case RuleRole::Applicability: return "Applicability";
    case RuleRole::DefaultValue: return "Default";
    case RuleRole::Structural: return "Structural reference";
    case RuleRole::Association: return "Optional association";
    }
    return {};
}


namespace {
OptionState State(const EngineJson& row) {
    return ReadEngineEnum<OptionState>(row, {
        {"Available", OptionState::Available}, {"Blocked", OptionState::Blocked},
        {"Inapplicable", OptionState::Inapplicable}, {"Unknown", OptionState::Unknown},
    });
}

ConstraintKind ReadKind(const EngineJson& row) {
    return ReadEngineEnum<ConstraintKind>(row, {
        {"independent", ConstraintKind::Independent}, {"theme", ConstraintKind::Theme},
        {"mode", ConstraintKind::Mode}, {"piece", ConstraintKind::Piece},
        {"property", ConstraintKind::Property}, {"action", ConstraintKind::Action},
    });
}
}

struct ConstraintSession::Model {
    Model(const Graph& visual, const EngineCatalog& catalog) : graph(visual) {
        cge_constraints* session = nullptr;
        EngineOutput output;
        const auto status = cge_v1_constraints_open(catalog.Get(), &session, output.Error());
        handle.reset(session);
        output.Check(status);
        if (!handle) throw std::runtime_error("CatgirlGraphEngine returned no constraint session");
        Refresh();
    }

    EngineJson Read(std::size_t first, uint64_t count) const {
        EngineOutput output;
        const auto status = cge_v1_constraints_read(handle.get(), first, count, output.Result(), output.Error());
        return output.Read(status);
    }

    void Refresh(std::optional<std::size_t> toggled = {}) {
        auto snapshot = toggled ? Read(*toggled, 1) : Read(0, UINT64_MAX);
        // A successful toggle changes its own domain. Propagation can also
        // change other domains' context or selection without an option-state delta.
        if (toggled && snapshot.at("lastDomains") != 1) {
            toggled.reset();
            snapshot = Read(0, UINT64_MAX);
        }
        const auto count = snapshot.at("domainCount").get<std::size_t>();
        const auto& rows = snapshot.at("domains");
        if (rows.size() != (toggled ? 1 : count) || (toggled && count != domains.size()))
            throw std::runtime_error("Incomplete constraint snapshot");
        domains.resize(count);
        kinds.resize(count);
        multiple.resize(count);
        auto index = toggled.value_or(0);
        for (const auto& row : rows) {
            if (row.at("index") != index) throw std::runtime_error("Invalid constraint domain order");
            ConstraintDomain domain;
            domain.scope = ReadEngineScope(graph, row);
            domain.applicability = State(row.at("applicability"));
            domain.context = ReadEngineReason(graph, row.at("context"));
            domain.suggestion = ReadEngineReason(graph, row.at("suggestion"));
            for (const auto& option : row.at("options")) {
                domain.options.push_back({EngineVertex(graph, option.at("value")), State(option.at("state")),
                    option.at("selected"), ReadEngineReason(graph, option.at("reason"))});
            }
            domains[index] = std::move(domain);
            kinds[index] = ReadKind(row.at("kind"));
            multiple[index] = row.at("multiple").get<bool>();
            ++index;
        }
        revision = snapshot.at("revision");
        lastPasses = snapshot.at("lastPasses");
        lastDomains = snapshot.at("lastDomains");
        conflicts = snapshot.at("conflictCount");
        changes.clear();
        for (const auto& change : snapshot.at("changes")) {
            const auto index = change.at("domain").get<std::size_t>();
            if (index >= domains.size()) throw std::runtime_error("Invalid changed constraint domain");
            changes.push_back({index, EngineVertex(graph, change.at("value")), State(change.at("state"))});
        }
        const auto& profileRows = snapshot.at("profiles");
        profiles = {};
        profiles.complete = profileRows.at("complete");
        if (!profileRows.at("legacy").is_null()) profiles.legacy = EngineVertex(graph, profileRows.at("legacy"));
        for (const auto& row : profileRows.at("garments"))
            profiles.garments.push_back({EngineVertex(graph, row.at("slot")), EngineVertex(graph, row.at("piece")),
                EngineVertex(graph, row.at("declaration")), EngineVertex(graph, row.at("profile"))});
    }

    const Graph& graph;
    std::unique_ptr<cge_constraints, decltype(&cge_v1_constraints_release)> handle{nullptr, cge_v1_constraints_release};
    std::vector<ConstraintDomain> domains;
    std::vector<ConstraintKind> kinds;
    std::vector<bool> multiple;
    std::vector<ChangedOption> changes;
    OutfitProfiles profiles;
    std::size_t revision = 0, lastPasses = 0, lastDomains = 0, conflicts = 0;
};

ConstraintSession::ConstraintSession(const Graph& graph, const EngineCatalog& catalog)
    : catalog_(catalog), model_(std::make_unique<Model>(graph, catalog)) {}
ConstraintSession::~ConstraintSession() = default;

std::span<const ConstraintDomain> ConstraintSession::Domains() const { return model_->domains; }
std::span<const ChangedOption> ConstraintSession::Changes() const { return model_->changes; }
std::size_t ConstraintSession::Revision() const { return model_->revision; }
std::size_t ConstraintSession::LastPasses() const { return model_->lastPasses; }
std::size_t ConstraintSession::LastDomains() const { return model_->lastDomains; }
std::size_t ConstraintSession::ConflictCount() const { return model_->conflicts; }
ConstraintKind ConstraintSession::Kind(std::size_t domain) const { return model_->kinds.at(domain); }
bool ConstraintSession::Multiple(std::size_t domain) const { return model_->multiple.at(domain); }
OutfitProfiles ConstraintSession::Profiles() const { return model_->profiles; }

std::optional<std::size_t> ConstraintSession::Find(ConstraintScope scope) const {
    const auto found = std::ranges::find(model_->domains, scope, &ConstraintDomain::scope);
    if (found == model_->domains.end()) return {};
    return static_cast<std::size_t>(found - model_->domains.begin());
}

bool ConstraintSession::Toggle(std::size_t domain, Vertex option) {
    if (domain >= model_->domains.size() || option >= model_->graph.nodes.size()) return false;
    const auto scope = model_->domains[domain].scope;
    const auto& graph = model_->graph;
    const auto slot = scope.slot == NoConstraintVertex ? cge_utf8{} : EngineInput(graph.At(scope.slot).id);
    uint32_t changed = 0;
    EngineOutput output;
    output.Check(cge_v1_constraints_toggle(model_->handle.get(), EngineInput(graph.At(scope.axis).id), slot,
                                           EngineInput(graph.At(option).id), &changed, output.Error()));
    if (changed) model_->Refresh(domain);
    return changed != 0;
}
}  // namespace explorer
