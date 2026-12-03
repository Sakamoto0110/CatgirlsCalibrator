#pragma once

#include "Constraints.hpp"

#include <chrono>
#include <cstdint>
#include <functional>

namespace explorer {
enum class SearchMode { Find, Enumerate, Sample, Count };
enum class SearchStatus { Pending, Sat, Unsat, Unknown };
enum class SearchStop { Running, Witness, Exhausted, ResultLimit, StateLimit, TimeLimit, Cancelled };
enum class ValueUse { Effective, Hidden, Inapplicable, Neutral };

struct ScopedValue {
    ConstraintScope scope;
    Vertex value;
    bool operator==(const ScopedValue&) const = default;
};

struct SearchScope {
    ConstraintScope scope;
    // A missing pool uses all canonical choices in this scope.
    std::optional<std::vector<Vertex>> allowed;
};

struct SearchQuery {
    std::vector<SearchScope> scopes;
    std::vector<ScopedValue> locks;
    std::vector<ScopedValue> contains;
    // A single-choice scope can expose one neutral value that contributes no effective field.
    std::vector<ScopedValue> neutral;
    std::function<OptionState(const std::vector<ScopedValue>&)> checkContext;
    SearchMode mode = SearchMode::Find;
    std::uint64_t seed = 0;
    std::size_t maxStates = 100'000;
    std::size_t maxResults = 24;
    std::chrono::milliseconds maxTime{3000};
};

struct WitnessValue {
    ScopedValue choice;
    ValueUse use;
    bool locked;
};

struct ConfigurationWitness {
    std::vector<WitnessValue> raw;
};

struct SearchReport {
    SearchStatus status = SearchStatus::Pending;
    SearchStop stop = SearchStop::Running;
    std::size_t states = 0, pruned = 0, conflicts = 0, unresolved = 0, propagationPasses = 0;
    double elapsedMs = 0;
    bool countExact = false;
    std::string rawCount = "0", effectiveCount = "0";
    std::optional<std::string> independentCardinality;
    std::optional<ConstraintReason> firstConflict;
    std::vector<ConfigurationWitness> witnesses;
};

// Convert the graph's draft selections to immutable query inputs.
std::vector<ScopedValue> DraftLocks(const ConstraintSession& draft);
std::string_view SearchStatusName(SearchStatus status);
std::string_view SearchStopName(SearchStop reason);

class ConfigurationSearch {
public:
    ConfigurationSearch(const Graph& graph, SearchQuery query);
    ~ConfigurationSearch();
    ConfigurationSearch(const ConfigurationSearch&) = delete;
    ConfigurationSearch& operator=(const ConfigurationSearch&) = delete;
    // Call on the owning thread. Each call resumes the same backtracking stack.
    void Advance(std::chrono::milliseconds slice);
    void Cancel();
    const SearchReport& Report() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
}  // namespace explorer
