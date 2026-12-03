#include "ConfigurationSearch.hpp"

#include <algorithm>
#include <iomanip>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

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
using Clock = std::chrono::steady_clock;
constexpr auto Missing = NoConstraintVertex;

// Counts are nonnegative and only need addition and multiplication by a domain size.
class Cardinality {
public:
    explicit Cardinality(std::uint32_t value = 0) : limbs_{value} {}
    void Add(const Cardinality& other) {
        limbs_.resize(std::max(limbs_.size(), other.limbs_.size()), 0);
        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            const auto sum = limbs_[i] + carry + (i < other.limbs_.size() ? other.limbs_[i] : 0);
            limbs_[i] = static_cast<std::uint32_t>(sum % Base);
            carry = sum / Base;
        }
        if (carry) limbs_.push_back(static_cast<std::uint32_t>(carry));
    }
    void Multiply(std::size_t factor) {
        if (factor <= UINT32_MAX) {
            std::uint64_t carry = 0;
            for (auto& limb : limbs_) {
                const auto product = limb * static_cast<std::uint64_t>(factor) + carry;
                limb = static_cast<std::uint32_t>(product % Base);
                carry = product / Base;
            }
            while (carry) {
                limbs_.push_back(static_cast<std::uint32_t>(carry % Base));
                carry /= Base;
            }
            if (!factor) limbs_.resize(1);
            return;
        }
        auto term = *this;
        *this = Cardinality{};
        for (; factor; factor >>= 1) {
            if (factor & 1) Add(term);
            term.Multiply(2);
        }
    }
    std::string String() const {
        std::ostringstream out;
        out << limbs_.back();
        for (std::size_t i = limbs_.size() - 1; i > 0; --i)
            out << std::setfill('0') << std::setw(9) << limbs_[i - 1];
        return out.str();
    }

private:
    static constexpr std::uint64_t Base = 1'000'000'000;
    std::vector<std::uint32_t> limbs_;
};

struct ScopeInput {
    bool included = false;
    bool requested = false;
    std::optional<std::vector<Vertex>> allowed;
    std::optional<Vertex> neutral;
    std::vector<Vertex> locked, contains;
};

struct Unit {
    std::size_t domain;
    ConstraintKind kind;
    std::size_t degree;
    std::vector<Vertex> values;
    bool forced = false;
    bool assigned = false;
};

struct Branch {
    std::size_t unit;
    std::vector<Vertex> values;
    std::size_t multiplicity = 1;
    std::size_t next = 0;
    Vertex applied = Missing;
    bool active = false;
    bool dormant = false;
};

int Order(ConstraintKind kind) {
    switch (kind) {
    case ConstraintKind::Mode: return 0;
    case ConstraintKind::Theme: return 1;
    case ConstraintKind::Piece: return 2;
    default: return 3;
    }
}
}  // namespace

struct ConfigurationSearch::State {
    State(const Graph& graph, SearchQuery request);
    std::size_t Resolve(ConstraintScope scope) const;
    void BuildUnits();
    void AddUnit(std::size_t index, std::vector<Vertex> group, bool optional);
    Branch Candidates(std::size_t unit) const;
    void Set(Branch& branch, bool assign);
    void Step();
    OptionState Validate();
    void Accept();
    void Finish(SearchStop stop);
    void UpdateReport();
    Vertex Choice(std::size_t domain) const;
    void Shuffle(std::vector<Vertex>& values);

    Clock::time_point start = Clock::now();
    ConstraintSession session;
    SearchQuery query;
    std::mt19937_64 random;
    SearchReport report;
    std::vector<ScopeInput> inputs;
    std::vector<Unit> units;
    std::vector<Branch> stack;
    std::set<std::vector<std::pair<std::size_t, Vertex>>> distinct;
    Cardinality rawCount;
    std::size_t mode = Missing, theme = Missing, effectiveCount = 0;
    bool descending = true, invalid = false, wardrobe = false, analytical = false;
};

ConfigurationSearch::State::State(const Graph& graph, SearchQuery request)
    : session(graph), query(std::move(request)), random(query.seed), inputs(session.Domains().size()) {
    if (query.scopes.empty() && query.locks.empty() && query.contains.empty())
        throw std::invalid_argument("Choose at least one configuration scope");
    for (auto& scope : query.scopes) {
        auto& input = inputs[Resolve(scope.scope)];
        if (input.requested) throw std::invalid_argument("Duplicate configuration scope");
        input.included = input.requested = true;
        input.allowed = std::move(scope.allowed);
    }
    const auto add = [&](const ScopedValue& entry, bool required) {
        auto& input = inputs[Resolve(entry.scope)];
        input.included = input.requested = true;
        if (std::ranges::find(input.locked, entry.value) == input.locked.end()) input.locked.push_back(entry.value);
        if (required) input.contains.push_back(entry.value);
    };
    for (const auto& lock : query.locks) add(lock, false);
    for (const auto& need : query.contains) add(need, true);
    for (const auto& entry : query.neutral) {
        const auto domain = Resolve(entry.scope);
        auto& input = inputs[domain];
        const auto& options = session.Domains()[domain].options;
        if (!input.included || input.neutral || session.Multiple(domain) ||
            std::ranges::find(options, entry.value, &EvaluatedOption::value) == options.end())
            throw std::invalid_argument("A requested single-choice scope can have one canonical neutral value");
        input.neutral = entry.value;
        if (std::ranges::find(input.contains, entry.value) != input.contains.end()) invalid = true;
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto kind = session.Kind(i);
        if (kind == ConstraintKind::Mode) mode = i;
        if (kind == ConstraintKind::Theme) theme = i;
        wardrobe |= inputs[i].included && (kind == ConstraintKind::Mode || kind == ConstraintKind::Piece ||
                                           kind == ConstraintKind::Property);
    }
    if (wardrobe) {
        if (theme != Missing) inputs[theme].included = true;
        for (std::size_t i = 0; i < inputs.size(); ++i)
            if (session.Kind(i) == ConstraintKind::Piece) inputs[i].included = true;
        if (mode == Missing || theme == Missing) {
            ++report.unresolved;
            Finish(SearchStop::Exhausted);
            return;
        }
        inputs[mode].included = true;
    }
    BuildUnits();
    if (!wardrobe && !query.checkContext) {
        Cardinality total(invalid ? 0 : 1);
        if (!invalid) for (const auto& unit : units) total.Multiply(unit.values.size());
        report.independentCardinality = total.String();
    }
}

std::size_t ConfigurationSearch::State::Resolve(ConstraintScope scope) const {
    const auto domain = session.Find(scope);
    if (!domain || session.Kind(*domain) == ConstraintKind::Action)
        throw std::invalid_argument("Unknown configuration scope or preset action");
    return *domain;
}

void ConfigurationSearch::State::BuildUnits() {
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto& input = inputs[i];
        if (!input.included) continue;
        const auto& domain = session.Domains()[i];
        const auto canonical = [&](Vertex value) {
            return std::ranges::find(domain.options, value, &EvaluatedOption::value) != domain.options.end();
        };
        if (!std::ranges::all_of(input.locked, canonical) ||
            (input.allowed && !std::ranges::all_of(*input.allowed, canonical)))
            throw std::invalid_argument("Value does not belong to its canonical scope");
        std::vector<Vertex> pool;
        for (const auto& option : domain.options)
            if (!input.allowed || std::ranges::find(*input.allowed, option.value) != input.allowed->end())
                pool.push_back(option.value);
        if (!std::ranges::all_of(input.locked, [&](Vertex value) {
            return std::ranges::find(pool, value) != pool.end();
        })) invalid = true;
        if (!session.Multiple(i)) {
            AddUnit(i, std::move(pool), false);
            continue;
        }
        std::map<std::string_view, std::vector<Vertex>> groups;
        for (const auto value : pool) {
            if (const auto group = session.ExclusionSlot(i, value)) groups[*group].push_back(value);
            else AddUnit(i, {value}, true);
        }
        for (auto& [_, group] : groups) AddUnit(i, std::move(group), true);
    }
}

void ConfigurationSearch::State::AddUnit(std::size_t index, std::vector<Vertex> group, bool optional) {
    std::vector<Vertex> locked;
    for (const auto value : group)
        if (std::ranges::find(inputs[index].locked, value) != inputs[index].locked.end()) locked.push_back(value);
    if (locked.size() > 1) invalid = true;
    const auto forced = !locked.empty();
    if (forced) group = std::move(locked);
    else if (optional) group.insert(group.begin(), Missing);
    const auto kind = session.Kind(index);
    std::size_t degree = 0;
    if (kind == ConstraintKind::Piece) {
        const auto slot = session.Domains()[index].scope.axis;
        for (std::size_t i = 0; i < inputs.size(); ++i)
            degree += inputs[i].included && session.Domains()[i].scope.slot == slot;
    }
    units.push_back({index, kind, degree, std::move(group), forced});
}

Vertex ConfigurationSearch::State::Choice(std::size_t domain) const {
    if (domain == Missing) return Missing;
    const auto& options = session.Domains()[domain].options;
    const auto found = std::ranges::find(options, true, &EvaluatedOption::selected);
    return found == options.end() ? Missing : found->value;
}

Branch ConfigurationSearch::State::Candidates(std::size_t index) const {
    const auto& unit = units[index];
    const auto& read = session.Domains()[unit.domain];
    const auto outfitMode = Choice(mode);
    const auto pieceInMode = unit.kind != ConstraintKind::Piece ||
        session.ModeIncludes(outfitMode, unit.domain).value_or(true);
    const auto inactive = !pieceInMode ||
        (unit.kind == ConstraintKind::Property && read.applicability == OptionState::Inapplicable);
    if (inactive && !unit.forced) {
        // Dormant canonical inputs contribute to the raw space only. A scope
        // pulled in solely for evaluation has no dormant input to enumerate.
        const auto factor = inputs[unit.domain].requested ? std::max<std::size_t>(1, unit.values.size()) : 1;
        Branch branch{index, {Missing}, factor};
        branch.dormant = true;
        return branch;
    }
    Branch branch{index, {}};
    for (const auto value : unit.values) {
        if (value == Missing || inactive) {
            branch.values.push_back(value);
            continue;
        }
        if (unit.kind == ConstraintKind::Piece) {
            if (session.PieceOffer(unit.domain, value, Choice(theme)) != OptionState::Blocked)
                branch.values.push_back(value);
            continue;
        }
        const auto option = std::ranges::find(read.options, value, &EvaluatedOption::value);
        if (option->state != OptionState::Blocked) branch.values.push_back(value);
    }
    return branch;
}

void ConfigurationSearch::State::Shuffle(std::vector<Vertex>& values) {
    // Rejection sampling fixes the mapping from the engine output to an index.
    // The resulting traversal order is seeded, with no uniformity guarantee.
    for (std::uint64_t n = values.size(); n > 1; --n) {
        const auto threshold = (std::uint64_t{0} - n) % n;
        auto draw = random();
        while (draw < threshold) draw = random();
        std::swap(values[n - 1], values[draw % n]);
    }
}

void ConfigurationSearch::State::Set(Branch& branch, bool assign) {
    auto& unit = units[branch.unit];
    if (assign) branch.applied = branch.values[branch.next++];
    if (branch.applied != Missing) {
        session.Toggle(unit.domain, branch.applied);
        report.propagationPasses += session.LastPasses();
    }
    unit.assigned = branch.active = assign;
}

OptionState ConfigurationSearch::State::Validate() {
    const auto outfitMode = Choice(mode);
    if (wardrobe && !session.ModeIncludes(outfitMode, mode).has_value()) return OptionState::Unknown;
    bool unknown = false;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (!inputs[i].included) continue;
        const auto& domain = session.Domains()[i];
        const auto kind = session.Kind(i);
        const bool inMode = kind == ConstraintKind::Piece && session.ModeIncludes(outfitMode, i).value_or(false);
        if (domain.applicability == OptionState::Unknown) unknown = true;
        if (!inputs[i].contains.empty() && domain.applicability == OptionState::Inapplicable) {
            if (!report.firstConflict) report.firstConflict = domain.context;
            return OptionState::Blocked;
        }
        for (const auto& option : domain.options) {
            if (!option.selected) continue;
            const auto offer = inMode ? session.PieceOffer(i, option.value, Choice(theme)) : OptionState::Available;
            if (option.state == OptionState::Blocked || offer == OptionState::Blocked) {
                if (!report.firstConflict) report.firstConflict = option.reason;
                return OptionState::Blocked;
            }
            unknown |= option.state == OptionState::Unknown || offer == OptionState::Unknown;
        }
    }
    return unknown ? OptionState::Unknown : OptionState::Available;
}

void ConfigurationSearch::State::Accept() {
    Cardinality multiplicity(1);
    for (const auto& branch : stack) if (branch.multiplicity != 1) multiplicity.Multiply(branch.multiplicity);
    std::vector<std::pair<std::size_t, Vertex>> key;
    ConfigurationWitness witness;
    const auto outfitMode = Choice(mode);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        if (!inputs[i].included) continue;
        const auto& domain = session.Domains()[i];
        for (const auto& option : domain.options) {
            if (!option.selected) continue;
            auto use = ValueUse::Effective;
            if (inputs[i].neutral == option.value) use = ValueUse::Neutral;
            else if (option.state == OptionState::Inapplicable) {
                const auto kind = session.Kind(i);
                const bool slot = kind == ConstraintKind::Piece || kind == ConstraintKind::Property;
                use = slot && session.ModeIncludes(outfitMode, i).value_or(false) ? ValueUse::Hidden : ValueUse::Inapplicable;
                // A visible piece can still remove one of its scoped properties.
                if (kind == ConstraintKind::Property && use == ValueUse::Hidden) {
                    const auto owner = session.Find({domain.scope.slot});
                    if (owner && session.Domains()[*owner].applicability == OptionState::Available)
                        use = ValueUse::Inapplicable;
                }
            }
            if (use == ValueUse::Effective) key.emplace_back(i, option.value);
            const auto& locks = inputs[i].locked;
            witness.raw.push_back({{domain.scope, option.value}, use, std::ranges::find(locks, option.value) != locks.end()});
        }
    }
    if (query.checkContext) {
        std::vector<ScopedValue> values;
        for (const auto& row : witness.raw) values.push_back(row.choice);
        const auto state = query.checkContext(values);
        if (state == OptionState::Unknown) {
            ++report.unresolved;
            return;
        }
        if (state != OptionState::Available) {
            ++report.conflicts;
            ++report.pruned;
            return;
        }
    }
    rawCount.Add(multiplicity);
    if (!distinct.insert(std::move(key)).second) return;
    ++effectiveCount;
    report.status = SearchStatus::Sat;
    if (query.mode != SearchMode::Count || report.witnesses.empty())
        report.witnesses.push_back(std::move(witness));
    if (query.mode == SearchMode::Count && report.independentCardinality) {
        analytical = true;
        Finish(SearchStop::Exhausted);
    } else if (query.mode == SearchMode::Find) Finish(SearchStop::Witness);
    else if (effectiveCount >= query.maxResults) Finish(SearchStop::ResultLimit);
}

void ConfigurationSearch::State::Step() {
    if (invalid) {
        ++report.conflicts;
        ++report.pruned;
        Finish(SearchStop::Exhausted);
        return;
    }
    if (descending) {
        ++report.states;
        int phase = 4;
        for (const auto& unit : units) if (!unit.assigned) phase = std::min(phase, Order(unit.kind));
        if (wardrobe && ((phase > 0 && !session.ModeIncludes(Choice(mode), mode).has_value()) ||
                        (phase >= 3 && session.HasUnmodeledFallback(Choice(mode))))) {
            ++report.unresolved;
            descending = false;
            return;
        }
        if (phase >= 3) {
            const auto validation = Validate();
            if (validation == OptionState::Blocked) {
                ++report.conflicts;
                ++report.pruned;
                descending = false;
                return;
            }
            if (phase == 4) {
                if (validation == OptionState::Unknown) ++report.unresolved;
                else Accept();
                descending = false;
                return;
            }
        }
        std::optional<Branch> best;
        for (std::size_t i = 0; i < units.size(); ++i) {
            if (units[i].assigned || Order(units[i].kind) != phase) continue;
            auto candidate = Candidates(i);
            if (!best || candidate.values.size() < best->values.size() ||
                (candidate.values.size() == best->values.size() && units[i].degree > units[best->unit].degree))
                best = std::move(candidate);
        }
        const auto& unit = units[best->unit];
        if (!best->dormant && unit.values.size() > best->values.size()) {
            report.pruned += unit.values.size() - best->values.size();
            report.conflicts += unit.values.size() - best->values.size();
            if (!report.firstConflict) {
                const auto& domain = session.Domains()[unit.domain];
                const auto row = std::ranges::find_if(domain.options, [&](const auto& option) {
                    return option.state == OptionState::Blocked && option.reason &&
                           std::ranges::find(unit.values, option.value) != unit.values.end();
                });
                if (row != domain.options.end()) report.firstConflict = row->reason;
            }
        }
        if (query.mode == SearchMode::Sample) Shuffle(best->values);
        stack.push_back(std::move(*best));
    }
    if (stack.empty()) {
        Finish(SearchStop::Exhausted);
        return;
    }
    auto& branch = stack.back();
    if (branch.active) Set(branch, false);
    if (branch.next == branch.values.size()) {
        stack.pop_back();
        descending = false;
    } else {
        Set(branch, true);
        descending = true;
    }
}

void ConfigurationSearch::State::UpdateReport() {
    report.elapsedMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (analytical) report.rawCount = report.effectiveCount = *report.independentCardinality;
    else {
        report.rawCount = rawCount.String();
        report.effectiveCount = std::to_string(effectiveCount);
    }
}

void ConfigurationSearch::State::Finish(SearchStop stop) {
    report.stop = stop;
    report.countExact = stop == SearchStop::Exhausted && report.unresolved == 0;
    if (report.status != SearchStatus::Sat)
        report.status = report.countExact ? SearchStatus::Unsat : SearchStatus::Unknown;
    UpdateReport();
}

ConfigurationSearch::ConfigurationSearch(const Graph& graph, SearchQuery query)
    : state_(std::make_unique<State>(graph, std::move(query))) {}
ConfigurationSearch::~ConfigurationSearch() = default;
const SearchReport& ConfigurationSearch::Report() const { return state_->report; }

void ConfigurationSearch::Advance(std::chrono::milliseconds slice) {
    const auto deadline = Clock::now() + slice;
    while (state_->report.stop == SearchStop::Running && Clock::now() < deadline) {
        if (state_->report.states >= state_->query.maxStates) state_->Finish(SearchStop::StateLimit);
        else if (Clock::now() - state_->start >= state_->query.maxTime) state_->Finish(SearchStop::TimeLimit);
        else if (state_->query.maxResults == 0) state_->Finish(SearchStop::ResultLimit);
        else state_->Step();
    }
    if (state_->report.stop == SearchStop::Running) state_->UpdateReport();
}

void ConfigurationSearch::Cancel() {
    if (state_->report.stop == SearchStop::Running) state_->Finish(SearchStop::Cancelled);
}
}  // namespace explorer
