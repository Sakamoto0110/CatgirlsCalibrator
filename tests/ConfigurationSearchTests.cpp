#include "ConfigurationSearch.hpp"
#include "GraphEngine.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>

using namespace explorer;
using Json = nlohmann::json;
using namespace std::chrono_literals;

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

const std::string Vars = "catalog#/k:vars/k:";
const std::string Mode = "outfits#/k:modes";
const std::string Slots = "outfits#/k:slots/k:";
const std::string Props = "outfits#/k:props/k:";
const std::string Colors = "catalog#/k:lists/k:colors/id:";

struct Fixture {
    const Graph& graph;
    const EngineCatalog& catalog;
    Vertex Id(const std::string& key) const { return graph.ids.at(key); }
    SearchScope Domain(const std::string& axis, const std::string& slot, std::initializer_list<std::string> values) const {
        std::vector<Vertex> allowed;
        for (const auto& value : values) allowed.push_back(Id(value));
        return {{Id(axis), slot.empty() ? NoConstraintVertex : Id(slot)}, std::move(allowed)};
    }
    ScopedValue Pick(std::string axis, std::string value, std::string slot = {}) const {
        return {Domain(axis, slot, {}).scope, Id(value)};
    }
    std::string IdOrEmpty(Vertex v) const { return v == NoConstraintVertex ? "" : graph.At(v).id; }
};

SearchReport Run(const Fixture& f, const SearchQuery& query) {
    ConfigurationSearch search(f.graph, f.catalog, query);
    while (search.Report().stop == SearchStop::Running) search.Advance(2ms);
    return search.Report();
}

Json Evidence(const Fixture& f, const SearchReport& r) {
    Json witnesses = Json::array();
    for (const auto& witness : r.witnesses) {
        Json values = Json::array();
        for (const auto& value : witness.raw) {
            const auto scope = value.choice.scope;
            values.push_back({{"axis", f.IdOrEmpty(scope.axis)}, {"slot", f.IdOrEmpty(scope.slot)},
                {"id", f.IdOrEmpty(value.choice.value)}, {"locked", value.locked},
                {"use", value.use == ValueUse::Effective ? "effective" :
                        value.use == ValueUse::Hidden ? "hidden" : "inapplicable"}});
        }
        witnesses.push_back(std::move(values));
    }
    return {{"status", SearchStatusName(r.status)}, {"stop", SearchStopName(r.stop)}, {"states", r.states},
        {"pruned", r.pruned}, {"conflicts", r.conflicts}, {"unresolved", r.unresolved},
        {"propagationPasses", r.propagationPasses}, {"elapsedMs", r.elapsedMs}, {"exact", r.countExact},
        {"raw", r.rawCount}, {"effective", r.effectiveCount}, {"witnesses", std::move(witnesses)},
        {"independentCardinality", r.independentCardinality.value_or("")}};
}

void ValidateWitness(const Fixture& f, const ConfigurationWitness& witness) {
    ConstraintSession session(f.graph, f.catalog);
    for (const auto& row : witness.raw)
        Check(session.Toggle(session.Find(row.choice.scope).value(), row.choice.value), "Witness has a noncanonical value");
    Check(session.ConflictCount() == 0, "Witness failed independent evaluator replay");
    for (const auto& row : witness.raw) {
        const auto& domain = session.Domains()[session.Find(row.choice.scope).value()];
        const auto option = std::ranges::find(domain.options, row.choice.value, &EvaluatedOption::value);
        const auto expected = row.use == ValueUse::Effective ? OptionState::Available : OptionState::Inapplicable;
        Check(option->selected && option->state == expected, "Witness applicability differs on evaluator replay");
    }
}

Json Conditional(const Fixture& f) {
    const auto theme = Vars + "theme";
    const auto full = Slots + "full", legs = Slots + "legs", feet = Slots + "feet";
    const auto idol = theme + "/k:options/id:idol", gothic = theme + "/k:options/id:gothic";
    const auto plain = full + "/k:pieces/id:cardigan", street = full + "/k:pieces/id:street";
    const auto idolPiece = full + "/k:pieces/id:theme-idol", gothicPiece = full + "/k:pieces/id:theme-gothic";
    const auto accent = Props + "accent";
    SearchQuery query;
    query.mode = SearchMode::Enumerate;
    query.maxResults = 200;
    query.locks = {f.Pick(Mode, Mode + "/id:ready")};
    query.scopes = {
        f.Domain(theme, {}, {idol, gothic}), f.Domain(full, {}, {plain, street, idolPiece, gothicPiece}),
        f.Domain(legs, {}, {legs + "/k:pieces/id:none", legs + "/k:pieces/id:striped"}),
        f.Domain(feet, {}, {feet + "/k:pieces/id:none", feet + "/k:pieces/id:loafers"}),
        f.Domain(accent, full, {Colors + "beige", Colors + "cream"}),
    };

    // Deliberately exhaustive, using the original evaluator only after choosing
    // every axis. No solver metadata, pruning, deduplication code, or raw factors.
    ConstraintSession oracle(f.graph, f.catalog);
    oracle.Toggle(oracle.Find(query.locks[0].scope).value(), query.locks[0].value);
    std::set<std::vector<Vertex>> projected;
    std::size_t raw = 0, combinations = 0;
    std::vector<Vertex> picked;
    const auto enumerate = [&](auto&& visit, std::size_t depth) -> void {
        if (depth == query.scopes.size()) {
            ++combinations;
            if (oracle.ConflictCount()) return;
            std::vector<Vertex> effective;
            for (std::size_t i = 0; i < picked.size(); ++i) {
                const auto& domain = oracle.Domains()[oracle.Find(query.scopes[i].scope).value()];
                const auto row = std::ranges::find(domain.options, picked[i], &EvaluatedOption::value);
                if (row->state == OptionState::Unknown) throw std::runtime_error("Exhaustive slice expected known rules");
                effective.push_back(row->state == OptionState::Available ? row->value : NoConstraintVertex);
            }
            ++raw;
            projected.insert(std::move(effective));
            return;
        }
        const auto& scope = query.scopes[depth];
        const auto domain = oracle.Find(scope.scope).value();
        for (const auto value : *scope.allowed) {
            oracle.Toggle(domain, value);
            picked.push_back(value);
            visit(visit, depth + 1);
            picked.pop_back();
            oracle.Toggle(domain, value);
        }
    };
    enumerate(enumerate, 0);
    const auto r = Run(f, query);
    Check(r.status == SearchStatus::Sat && r.countExact && r.rawCount == std::to_string(raw) &&
          r.effectiveCount == std::to_string(projected.size()) && raw > projected.size() && r.pruned,
          "Conditional results disagree with exhaustive enumeration");
    std::set<std::vector<Vertex>> actual;
    for (const auto& witness : r.witnesses) {
        ValidateWitness(f, witness);
        std::vector<Vertex> effective;
        for (const auto& scope : query.scopes) {
            const auto row = std::ranges::find_if(witness.raw, [&](const auto& value) {
                return value.choice.scope == scope.scope && value.use == ValueUse::Effective;
            });
            effective.push_back(row == witness.raw.end() ? NoConstraintVertex : row->choice.value);
        }
        actual.insert(std::move(effective));
    }
    Check(actual == projected, "Conditional witness projection differs from the exhaustive set");

    auto cannot = query;
    cannot.locks.push_back(f.Pick(full, idolPiece));
    cannot.locks.push_back(f.Pick(theme, gothic));
    const auto unsat = Run(f, cannot);
    Check(unsat.status == SearchStatus::Unsat && unsat.countExact && unsat.pruned, "Theme conflict was not proved");
    auto hidden = query;
    hidden.locks.push_back(f.Pick(full, street));
    hidden.locks.push_back(f.Pick(feet, feet + "/k:pieces/id:loafers"));
    const auto retained = Run(f, hidden);
    Check(retained.status == SearchStatus::Sat && std::ranges::any_of(retained.witnesses[0].raw, [&](const auto& row) {
        return row.choice.value == f.Id(feet + "/k:pieces/id:loafers") && row.use == ValueUse::Hidden && row.locked;
    }), "An explicitly hidden value was not retained");
    hidden.contains.push_back(hidden.locks.back());
    Check(Run(f, hidden).status == SearchStatus::Unsat, "Hidden is not the same as effective containment");

    auto evidence = Evidence(f, r);
    evidence["exhaustive"] = {{"combinations", combinations}, {"raw", raw}, {"effective", projected.size()}};
    evidence["conflictingTheme"] = Evidence(f, unsat);
    evidence["hiddenLock"] = Evidence(f, retained);
    return evidence;
}

Json Independent(const Fixture& f) {
    SearchQuery query;
    query.mode = SearchMode::Enumerate;
    query.maxResults = 20;
    const auto hair = Vars + "hairAccessory";
    query.scopes = {
        f.Domain(hair, {}, {hair + "/k:options/id:ribbons", hair + "/k:options/id:bigbows"}),
        f.Domain(Vars + "camera", {}, {Vars + "camera/k:options/id:knees", Vars + "camera/k:options/id:full"}),
    };
    const auto exact = Run(f, query);
    Check(exact.countExact && exact.rawCount == "6" && exact.effectiveCount == "6", "Picker group cardinality is wrong");
    for (const auto& witness : exact.witnesses) ValidateWitness(f, witness);

    query.mode = SearchMode::Sample;
    query.seed = 42;
    query.maxResults = 3;
    const auto first = Run(f, query), repeated = Run(f, query);
    const auto values = [&](const SearchReport& report) { return Evidence(f, report)["witnesses"]; };
    Check(first.status == SearchStatus::Sat && first.stop == SearchStop::ResultLimit && !first.countExact &&
          values(first) == values(repeated), "Seed or result bounds are unstable");
    const auto other = [&] {
        auto copy = query;
        copy.seed = 212;
        return Run(f, copy);
    }();
    Check(values(first) != values(other), "Seed is not used");

    SearchQuery huge;
    huge.mode = SearchMode::Count;
    const ConstraintSession model(f.graph, f.catalog);
    for (std::size_t i = 0; i < model.Domains().size(); ++i)
        if (model.Kind(i) == ConstraintKind::Independent && !model.Multiple(i))
            huge.scopes.push_back({model.Domains()[i].scope, {}});
    const auto counted = Run(f, huge);
    Check(counted.countExact && counted.effectiveCount.size() > 20 &&
          counted.effectiveCount == counted.independentCardinality && counted.states <= huge.scopes.size() + 1,
          "Independent count was truncated, overflowed, or enumerated");
    ValidateWitness(f, counted.witnesses[0]);
    auto largeEvidence = Evidence(f, counted);
    largeEvidence["scopes"] = Json::array();
    for (const auto& scope : huge.scopes) largeEvidence["scopes"].push_back(f.IdOrEmpty(scope.scope.axis));
    return {{"picker", Evidence(f, exact)}, {"sampleSeed42", Evidence(f, first)}, {"independentProduct", largeEvidence}};
}

Json LimitsAndSharedScopes(const Fixture& f) {
    const auto top = Slots + "top", bottom = Slots + "bottom", underTop = Slots + "underTop";
    SearchQuery shared;
    shared.locks = {f.Pick(Mode, Mode + "/id:pieces"), f.Pick(top, top + "/k:pieces/id:buildblouse"),
        f.Pick(bottom, bottom + "/k:pieces/id:pleated"), f.Pick(underTop, underTop + "/k:pieces/id:softbra")};
    const auto beige = Colors + "beige", cream = Colors + "cream";
    shared.contains = {f.Pick(Props + "color", beige, top), f.Pick(Props + "color", cream, bottom),
                       f.Pick(Vars + "hairDyeColor", beige)};
    const auto r = Run(f, shared);
    Check(r.status == SearchStatus::Sat, "Slot-specific locks or shared canonical options were rejected");
    ValidateWitness(f, r.witnesses[0]);
    for (const auto& item : shared.contains) Check(std::ranges::any_of(r.witnesses[0].raw, [&](const auto& row) {
        return row.choice == item && row.locked && row.use == ValueUse::Effective;
    }), "Containment lost the canonical option or scope");

    SearchQuery ambiguous;
    ambiguous.locks = {f.Pick(Mode, Mode + "/id:pieces")};
    for (const auto slot : {"top", "bottom", "underTop", "underBottom", "outer", "legs", "feet"}) {
        const auto axis = Slots + slot;
        ambiguous.locks.push_back(f.Pick(axis, axis + "/k:pieces/id:none"));
    }
    ambiguous.locks.push_back(f.Pick(Vars + "theme", Vars + "theme/k:options/id:gothic"));
    const auto unknown = Run(f, ambiguous);
    Check(unknown.status == SearchStatus::Unknown && unknown.stop == SearchStop::Exhausted &&
          unknown.unresolved && !unknown.countExact, "Unmodeled wardrobe fallback was treated as solved");

    auto limited = shared;
    limited.maxStates = 1;
    const auto state = Run(f, limited);
    Check(state.status == SearchStatus::Unknown && state.stop == SearchStop::StateLimit, "State budget was ignored");
    limited.maxStates = shared.maxStates;
    limited.maxTime = 0ms;
    const auto timed = Run(f, limited);
    Check(timed.status == SearchStatus::Unknown && timed.stop == SearchStop::TimeLimit, "Time budget was ignored");
    ConfigurationSearch cancelled(f.graph, f.catalog, shared);
    cancelled.Advance(0ms);
    cancelled.Cancel();
    cancelled.Advance(2ms);
    Check(cancelled.Report().status == SearchStatus::Unknown && cancelled.Report().stop == SearchStop::Cancelled &&
          !cancelled.Report().countExact, "Cancelled search resumed or reported a proof");
    return {{"shared", Evidence(f, r)}, {"fallback", Evidence(f, unknown)}, {"stateLimit", Evidence(f, state)},
        {"timeLimit", Evidence(f, timed)}, {"cancelled", Evidence(f, cancelled.Report())}};
}

Json ExpansionSubspace(const Fixture& f) {
    const auto full = Slots + "full", legs = Slots + "legs", feet = Slots + "feet";
    const auto classic = full + "/k:pieces/id:exp2-bikini-classic";
    const auto builder = full + "/k:pieces/id:exp2-bikini-builder";
    const auto topCut = Props + "exp2SwimTopCut", bottomCut = Props + "exp2SwimBottomCut";
    const auto finish = Props + "exp2SwimFinish";
    const auto hidden = f.Pick(legs, legs + "/k:pieces/id:thighhigh");
    SearchQuery query;
    query.mode = SearchMode::Enumerate;
    query.locks = {f.Pick(Mode, Mode + "/id:ready"), f.Pick(Vars + "theme", Vars + "theme/k:options/id:gothic"),
                   hidden, f.Pick(feet, feet + "/k:pieces/id:loafers")};
    query.scopes = {
        f.Domain(full, {}, {classic, builder}),
        f.Domain(topCut, full, {topCut + "/k:options/id:exp2-triangle", topCut + "/k:options/id:exp2-halter"}),
        f.Domain(bottomCut, full, {bottomCut + "/k:options/id:exp2-mid-rise", bottomCut + "/k:options/id:exp2-high-waist"}),
        f.Domain(finish, full, {finish + "/k:options/id:exp2-matte", finish + "/k:options/id:exp2-ribbed"}),
    };

    ConstraintSession oracle(f.graph, f.catalog);
    for (const auto& lock : query.locks) oracle.Toggle(oracle.Find(lock.scope).value(), lock.value);
    std::vector<Vertex> inputs;
    std::set<std::vector<Vertex>> expected;
    std::size_t raw = 0;
    const auto enumerate = [&](auto&& visit, std::size_t depth) -> void {
        if (depth == query.scopes.size()) {
            if (oracle.ConflictCount()) return;
            ++raw;
            std::vector<Vertex> effective;
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const auto& options = oracle.Domains()[oracle.Find(query.scopes[i].scope).value()].options;
                const auto row = std::ranges::find(options, inputs[i], &EvaluatedOption::value);
                Check(row->state == OptionState::Available || row->state == OptionState::Inapplicable,
                      "Exhaustive expansion slice was not decided");
                effective.push_back(row->state == OptionState::Available ? row->value : NoConstraintVertex);
            }
            expected.insert(std::move(effective));
            return;
        }
        const auto& scope = query.scopes[depth];
        const auto domain = oracle.Find(scope.scope).value();
        for (const auto value : *scope.allowed) {
            inputs.push_back(value);
            oracle.Toggle(domain, value);
            visit(visit, depth + 1);
            oracle.Toggle(domain, value);
            inputs.pop_back();
        }
    };
    enumerate(enumerate, 0);
    const auto report = Run(f, query);
    Check(report.status == SearchStatus::Sat && report.countExact && raw == 16 && expected.size() == 9 &&
          report.rawCount == std::to_string(raw) && report.effectiveCount == std::to_string(expected.size()),
          "Expanded property counts differ from the exhaustive subspace");
    std::set<std::vector<Vertex>> actual;
    for (const auto& witness : report.witnesses) {
        ValidateWitness(f, witness);
        Check(std::ranges::any_of(witness.raw, [&](const auto& row) {
            return row.choice == hidden && row.locked && row.use == ValueUse::Hidden;
        }), "Coverage erased the raw legwear lock");
        std::vector<Vertex> effective;
        for (const auto& scope : query.scopes) {
            const auto row = std::ranges::find_if(witness.raw, [&](const auto& value) {
                return value.choice.scope == scope.scope && value.use == ValueUse::Effective;
            });
            effective.push_back(row == witness.raw.end() ? NoConstraintVertex : row->choice.value);
        }
        actual.insert(std::move(effective));
    }
    Check(actual == expected, "Expanded witness projection differs from the exhaustive evaluator");
    query.contains = {hidden};
    const auto required = Run(f, query);
    Check(required.status == SearchStatus::Unsat && required.countExact,
          "A hidden raw lock incorrectly qualified as effective containment");
    return {{"subspace", Evidence(f, report)}, {"hiddenContainment", Evidence(f, required)}};
}
}  // namespace

int main(int argc, char** argv) {
    try {
        Check(argc == 2 || argc == 3, "Expected the real graph path and optional evidence output");
        const auto catalog = EngineCatalog::FromGraph(argv[1]);
        const auto graph = Graph::FromCatalog(catalog);
        const Fixture fixture{graph, catalog};
        const Json result = {{"conditional", Conditional(fixture)}, {"independent", Independent(fixture)},
            {"scopesAndLimits", LimitsAndSharedScopes(fixture)}, {"expansion02", ExpansionSubspace(fixture)}};
        if (argc == 3) {
            std::ofstream output(argv[2]);
            output << result.dump(2) << '\n';
            Check(static_cast<bool>(output), "Cannot write search evidence");
        }
        std::cout << "PASS conditional exhaustive parity, independent cardinality, shared scopes, seeds and limits\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
