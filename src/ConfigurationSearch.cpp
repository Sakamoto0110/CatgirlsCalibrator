#include "ConfigurationSearch.hpp"
#include "GraphEngine.hpp"

#include <algorithm>

namespace explorer {
std::vector<ScopedValue> DraftLocks(const ConstraintSession& draft) {
    std::vector<ScopedValue> result;
    for (const auto& domain : draft.Domains())
        for (const auto& option : domain.options)
            if (option.selected) result.push_back({domain.scope, option.value});
    return result;
}

std::string_view SearchStatusName(SearchStatus status) {
    switch (status) {
    case SearchStatus::Pending: return "Pending";
    case SearchStatus::Sat: return "SAT";
    case SearchStatus::Unsat: return "UNSAT";
    case SearchStatus::Unknown: return "UNKNOWN";
    }
    return {};
}

std::string_view SearchStopName(SearchStop reason) {
    switch (reason) {
    case SearchStop::Running: return "Searching";
    case SearchStop::Witness: return "Witness found";
    case SearchStop::Exhausted: return "Search exhausted";
    case SearchStop::ResultLimit: return "Result limit";
    case SearchStop::StateLimit: return "State limit";
    case SearchStop::TimeLimit: return "Time limit";
    case SearchStop::Cancelled: return "Cancelled";
    }
    return {};
}


namespace {
std::string_view ModeName(SearchMode mode) {
    switch (mode) {
    case SearchMode::Find: return "find";
    case SearchMode::Enumerate: return "enumerate";
    case SearchMode::Sample: return "sample";
    case SearchMode::Count: return "count";
    }
    throw std::invalid_argument("Unknown configuration search mode");
}

EngineJson WriteChoices(const Graph& graph, const std::vector<ScopedValue>& values) {
    auto rows = EngineJson::array();
    for (const auto& value : values) {
        auto row = WriteEngineScope(graph, value.scope);
        row["value"] = graph.At(value.value).id;
        rows.push_back(std::move(row));
    }
    return rows;
}

EngineJson WriteQuery(const Graph& graph, const SearchQuery& query) {
    auto scopes = EngineJson::array();
    for (const auto& scope : query.scopes) {
        auto row = WriteEngineScope(graph, scope.scope);
        if (scope.allowed) {
            auto values = EngineJson::array();
            for (const auto value : *scope.allowed) values.push_back(graph.At(value).id);
            row["values"] = std::move(values);
        }
        scopes.push_back(std::move(row));
    }
    return {{"mode", ModeName(query.mode)}, {"seed", query.seed}, {"maxStates", query.maxStates},
        {"maxResults", query.maxResults}, {"milliseconds", std::max(query.maxTime, std::chrono::milliseconds::zero()).count()},
        {"scopes", std::move(scopes)}, {"locks", WriteChoices(graph, query.locks)},
        {"contains", WriteChoices(graph, query.contains)}, {"neutral", WriteChoices(graph, query.neutral)}};
}

SearchReport ReadReport(const Graph& graph, const EngineJson& row) {
    SearchReport report;
    report.status = ReadEngineEnum<SearchStatus>(row.at("status"), {
        {"Pending", SearchStatus::Pending}, {"SAT", SearchStatus::Sat},
        {"UNSAT", SearchStatus::Unsat}, {"UNKNOWN", SearchStatus::Unknown},
    });
    report.stop = ReadEngineEnum<SearchStop>(row.at("stop"), {
        {"Searching", SearchStop::Running}, {"Witness found", SearchStop::Witness},
        {"Search exhausted", SearchStop::Exhausted}, {"Result limit", SearchStop::ResultLimit},
        {"State limit", SearchStop::StateLimit}, {"Time limit", SearchStop::TimeLimit}, {"Cancelled", SearchStop::Cancelled},
    });
    report.states = row.at("states");
    report.pruned = row.at("pruned");
    report.conflicts = row.at("conflicts");
    report.unresolved = row.at("unresolved");
    report.propagationPasses = row.at("propagationPasses");
    report.elapsedMs = row.at("elapsedMs");
    report.countExact = row.at("countExact");
    report.rawCount = row.at("rawCount");
    report.effectiveCount = row.at("effectiveCount");
    if (!row.at("independentCardinality").is_null())
        report.independentCardinality = row.at("independentCardinality").get<std::string>();
    report.firstConflict = ReadEngineReason(graph, row.at("firstConflict"));
    for (const auto& values : row.at("witnesses")) {
        ConfigurationWitness witness;
        for (const auto& value : values) {
            const auto use = ReadEngineEnum<ValueUse>(value.at("use"), {
                {"effective", ValueUse::Effective}, {"hidden", ValueUse::Hidden},
                {"inapplicable", ValueUse::Inapplicable}, {"neutral", ValueUse::Neutral},
            });
            witness.raw.push_back({{ReadEngineScope(graph, value), EngineVertex(graph, value.at("value"))},
                                   use, value.at("locked")});
        }
        report.witnesses.push_back(std::move(witness));
    }
    return report;
}
}

struct ConfigurationSearch::State {
    State(const Graph& visual, const EngineCatalog& catalog, const SearchQuery& query) : graph(visual) {
        auto request = WriteQuery(graph, query).dump();
        cge_search* worker = nullptr;
        EngineOutput output;
        const auto status = cge_v1_search_open(catalog.Get(), nullptr, EngineInput(request), &worker, output.Error());
        handle.reset(worker);
        output.Check(status);
        if (!handle) throw std::runtime_error("CatgirlGraphEngine returned no configuration search");
        Refresh();
    }

    void Refresh() {
        EngineOutput output;
        const auto status = cge_v1_search_read(handle.get(), output.Result(), output.Error());
        report = ReadReport(graph, output.Read(status));
    }

    const Graph& graph;
    std::unique_ptr<cge_search, decltype(&cge_v1_search_release)> handle{nullptr, cge_v1_search_release};
    SearchReport report;
};

ConfigurationSearch::ConfigurationSearch(const Graph& graph, const EngineCatalog& catalog, const SearchQuery& query)
    : state_(std::make_unique<State>(graph, catalog, query)) {}
ConfigurationSearch::~ConfigurationSearch() = default;

const SearchReport& ConfigurationSearch::Report() const { return state_->report; }

void ConfigurationSearch::Advance(std::chrono::milliseconds slice) {
    if (slice <= std::chrono::milliseconds::zero() || Report().stop != SearchStop::Running) return;
    const auto duration = std::min(slice, std::chrono::milliseconds{UINT32_MAX});
    uint32_t done = 0;
    EngineOutput output;
    output.Check(cge_v1_search_advance(state_->handle.get(), static_cast<uint32_t>(duration.count()), &done, output.Error()));
    state_->Refresh();
    if ((done != 0) != (Report().stop != SearchStop::Running))
        throw std::runtime_error("The CatgirlGraphEngine search completion flags disagree");
}

void ConfigurationSearch::Cancel() {
    if (Report().stop != SearchStop::Running) return;
    EngineOutput output;
    output.Check(cge_v1_search_cancel(state_->handle.get(), output.Error()));
    state_->Refresh();
}
}  // namespace explorer
