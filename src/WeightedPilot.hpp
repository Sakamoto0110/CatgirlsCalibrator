#pragma once

#include "GraphEngine.hpp"

#include <span>

namespace explorer {
#if defined(CGE_SCENE_WEIGHTED_RANK) && defined(CGE_SCENE_WEIGHTED_SAMPLE)
inline constexpr bool WeightedSelectionAvailable = true;
#else
inline constexpr bool WeightedSelectionAvailable = false;
#endif

struct WeightedCase {
    std::string id, label;
    EngineJson draft, request;
};

std::vector<WeightedCase> LoadWeightedPilot(const std::filesystem::path& file);
EngineJson ReplayWeightedPilot(const EngineCatalog& catalog, const std::vector<WeightedCase>& cases);
std::optional<std::size_t> WeightedGraphEdge(const Graph& graph, const EngineJson& contribution);

class WeightedInspection {
public:
    WeightedInspection(const EngineCatalog& catalog, const Graph& graph, std::vector<WeightedCase> cases);
    std::span<const WeightedCase> Cases() const { return cases_; }
    const WeightedCase& Case() const { return cases_.at(case_); }
    std::size_t CaseIndex() const { return case_; }
    const EngineJson& Result() const { return result_; }
    const EngineJson* Candidate() const;
    const EngineJson* Evaluation() const { return evaluation_.is_null() ? nullptr : &evaluation_; }
    const EngineJson* Contribution() const;
    std::optional<std::size_t> ContributionIndex() const { return contribution_; }
    std::size_t Revision() const { return revision_; }

    void ChooseCase(std::size_t index);
    void ChooseCandidate(std::optional<std::size_t> index);
    void ChooseContribution(std::size_t index);

private:
    const EngineCatalog& catalog_;
    const Graph& graph_;
    std::vector<WeightedCase> cases_;
    std::size_t case_ = 0, revision_ = 0;
    std::optional<std::size_t> candidate_, contribution_;
    EngineJson result_, evaluation_;
};
}  // namespace explorer
