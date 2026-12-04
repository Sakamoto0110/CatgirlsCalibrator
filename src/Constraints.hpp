#pragma once

#include "Graph.hpp"

#include <limits>
#include <memory>
#include <span>
#include <string_view>

namespace explorer {
class EngineCatalog;

inline constexpr Vertex NoConstraintVertex = std::numeric_limits<Vertex>::max();
enum class OptionState { Available, Blocked, Inapplicable, Unknown };
enum class RuleRole { Required, Applicability, DefaultValue, Structural, Association };
enum class ConstraintKind { Independent, Theme, Mode, Piece, Property, Action };
std::string_view OptionStateName(OptionState state);
std::string_view RuleRoleName(RuleRole role);

struct ConstraintScope {
    Vertex axis;
    Vertex slot = NoConstraintVertex;
    bool operator==(const ConstraintScope&) const = default;
};

struct ConstraintReason {
    RuleRole role;
    Vertex declaration;
    std::vector<Vertex> values;
    std::string explanation;
};

struct EvaluatedOption {
    Vertex value;
    OptionState state = OptionState::Available;
    bool selected = false;
    std::optional<ConstraintReason> reason;
};

struct ConstraintDomain {
    ConstraintScope scope;
    OptionState applicability = OptionState::Available;
    std::vector<EvaluatedOption> options;
    std::optional<ConstraintReason> context;
    std::optional<ConstraintReason> suggestion;
};

struct ChangedOption {
    std::size_t domain;
    Vertex value;
    OptionState state;
};

struct GarmentProfile {
    Vertex slot, piece, declaration, profile;
};

struct OutfitProfiles {
    std::vector<GarmentProfile> garments;
    std::optional<Vertex> legacy;
    bool complete = false;
};

// Graph vertices resolve canonical IDs. A property uses the same axis and option
// IDs across consumers, with the slot ID supplying the independent selection scope.
class ConstraintSession {
public:
    ConstraintSession(const Graph& graph, const EngineCatalog& catalog);
    ~ConstraintSession();
    ConstraintSession(const ConstraintSession&) = delete;
    ConstraintSession& operator=(const ConstraintSession&) = delete;

    std::span<const ConstraintDomain> Domains() const;
    std::optional<std::size_t> Find(ConstraintScope scope) const;
    bool Toggle(std::size_t domain, Vertex option);
    std::span<const ChangedOption> Changes() const;
    std::size_t Revision() const;
    std::size_t LastPasses() const;
    std::size_t LastDomains() const;
    std::size_t ConflictCount() const;
    ConstraintKind Kind(std::size_t domain) const;
    bool Multiple(std::size_t domain) const;
    OutfitProfiles Profiles() const;
    const EngineCatalog& Catalog() const { return catalog_; }

private:
    struct Model;
    const EngineCatalog& catalog_;
    std::unique_ptr<Model> model_;
};
}  // namespace explorer
