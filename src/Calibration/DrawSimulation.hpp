#pragma once

#include "Connections.hpp"

#include <array>

namespace explorer {
enum class DrawConnectionState { Unevaluated, Blocked, Eligible, Chosen };

struct DrawDomain {
    const Dimension* dimension;
    std::string owner;
    bool optional;
    std::size_t Size() const { return dimension->choices.size() + optional; }
};

struct DrawMatch {
    std::size_t alternative;
    DrawConnectionState state;
    EngineJson reasons;
};

struct DrawConnection {
    Vertex from, to;
    std::string scope, fromOwner, toOwner;
    std::optional<double> weight;
    std::optional<std::size_t> importedEdge;
    std::vector<DrawMatch> matches;
    DrawConnectionState state = DrawConnectionState::Unevaluated;
};

class DrawSimulation {
public:
    static constexpr std::size_t MaxChoices = 64;
    static constexpr std::array<std::string_view, 4> Temperatures{"low", "normal", "high", "chaos"};

    DrawSimulation(const EngineCatalog& catalog, const Graph& graph, std::string draft,
                   const EngineJson& fieldScopes, const Connections* preferences = nullptr);
    void Apply(Action action);
    void SyncPreferences();
    void EditSeed(std::u32string_view text, bool erase, bool clear, bool finish, bool cancel);
    const auto& Domains() const { return domains_; }
    std::size_t DomainIndex() const { return domain_; }
    const auto& Seed() const { return seed_; }
    bool EditingSeed() const { return editingSeed_; }
    std::string_view Temperature() const { return Temperatures[temperature_]; }
    const auto& Result() const { return result_; }
    const auto& Links() const { return links_; }
    const auto& Feedback() const { return feedback_; }
    bool HasResult() const { return !result_.is_null(); }
    bool ShowUnevaluated() const { return showUnevaluated_; }
    bool ChooseDomain() const { return chooseDomain_; }
    bool ShowAlternatives() const { return showAlternatives_; }
    std::size_t Alternative() const { return alternative_; }
    std::size_t Connection() const { return connection_; }
    std::size_t Revision() const { return revision_; }
    std::size_t OverlayRevision() const { return overlayRevision_; }

private:
    void Run();
    void Clear();
    std::vector<DrawConnection> Inspect(const EngineJson& result, const EngineJson& preferences) const;

    const EngineCatalog& catalog_;
    const Graph& graph_;
    const Connections* preferences_;
    std::string draft_;
    std::vector<std::string> actors_;
    std::vector<DrawDomain> domains_;
    std::size_t domain_ = 0, temperature_ = 1, revision_ = 0, overlayRevision_ = 0, preferenceEpoch_ = 0;
    std::size_t alternative_ = NoItem, connection_ = NoItem;
    std::string seed_ = "0", savedSeed_, feedback_;
    EngineJson result_;
    std::vector<DrawConnection> links_;
    bool editingSeed_ = false, chooseDomain_ = false, showAlternatives_ = false, showUnevaluated_ = false;
};
}  // namespace explorer
