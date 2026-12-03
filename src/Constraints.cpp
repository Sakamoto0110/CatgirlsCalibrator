#include "Constraints.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>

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

RuleRole RelationRole(std::string_view type) {
    if (type == "allows-value" || type == "fixed") return RuleRole::Required;
    if (type == "requires-theme" || type == "includes-slot" || type == "main-slot" || type == "covers-slot" ||
        type == "exposes-slot" || type == "uses-property" || type == "removes-property" ||
        type == "template-condition") return RuleRole::Applicability;
    if (type == "default" || type == "prefab-default") return RuleRole::DefaultValue;
    if (type == "co-occurrence") return RuleRole::Association;
    return RuleRole::Structural;
}

namespace {
constexpr auto Missing = NoConstraintVertex;
constexpr std::string_view SlotPrefix = "outfits.slot.";

std::string Member(const Node& node) {
    const auto start = node.pointer.find_last_of('/');
    std::string result;
    for (std::size_t i = start + 1; i < node.pointer.size(); ++i) {
        if (node.pointer[i] == '~' && i + 1 < node.pointer.size()) {
            const auto next = node.pointer[++i];
            result.push_back(next == '1' ? '/' : '~');
        } else result.push_back(node.pointer[i]);
    }
    return result;
}

Vertex Child(const Graph& graph, Vertex parent, std::string_view key) {
    if (parent == Missing) return Missing;
    for (const auto child : graph.At(parent).children)
        if (Member(graph.At(child)) == key) return child;
    return Missing;
}

std::string_view Value(const Graph& graph, Vertex vertex) {
    return vertex == Missing ? std::string_view{} : graph.At(vertex).value;
}

std::string_view ChoiceKey(const Graph& graph, Vertex vertex) {
    const auto& node = graph.At(vertex);
    return node.sourceId.empty() ? std::string_view(node.value) : std::string_view(node.sourceId);
}

Vertex Resolve(const Graph& graph, const Dimension& axis, std::string_view key) {
    Vertex found = Missing;
    for (const auto option : axis.choices) {
        if (ChoiceKey(graph, option) != key) continue;
        if (found != Missing) return Missing;
        found = option;
    }
    return found;
}

ConstraintReason Reason(RuleRole role, Vertex declaration, std::string message, std::vector<Vertex> values = {}) {
    return {role, declaration, std::move(values), std::move(message)};
}

struct PropertyRule { Vertex source, allow, fixed, suggested; };
struct PieceRule {
    Vertex piece, theme, requiredTheme, legs;
    std::map<std::size_t, Vertex> covers;
    std::map<Vertex, PropertyRule> properties;
    std::map<Vertex, Vertex> removals;
};
struct SlotRule { std::size_t domain; std::map<Vertex, PieceRule> pieces; };
struct ModeRule { Vertex mode, membership; std::vector<std::size_t> slots; std::size_t main; };
struct Context {
    OptionState state = OptionState::Available;
    std::optional<ConstraintReason> reason;
};
using Candidates = std::vector<std::vector<const PieceRule*>>;

bool IsProperty(const Dimension& axis) { return axis.name.starts_with("outfits.property."); }
bool IsSlot(const Dimension& axis) { return axis.name.starts_with(SlotPrefix); }
}  // namespace

struct ConstraintSession::Model {
    explicit Model(const Graph& graph);
    const Dimension& Axis(std::size_t domain) const { return *axes.at(domains[domain].scope.axis); }
    std::size_t AddDomain(const Dimension& axis, Vertex slot = Missing);
    void BuildOutfits();
    ConstraintDomain Draft(std::size_t index, Context context = {}) const;
    void Save(std::size_t index, ConstraintDomain result);
    void SelectionLimits(std::size_t index, ConstraintDomain& result) const;
    void EvaluatePlain(std::size_t index);
    Candidates PossiblePieces(const std::vector<Vertex>& themes) const;
    Context InMode(const ModeRule& rule, std::size_t target, const Candidates& possible) const;
    void Contexts(const std::vector<Vertex>& themes);
    void EvaluateProperty(std::size_t index);
    void EvaluateOutfits();

    const Graph& graph;
    std::unordered_map<Vertex, const Dimension*> axes;
    std::map<std::string, const Dimension*, std::less<>> names;
    std::map<std::pair<Vertex, Vertex>, std::size_t> domainIndex;
    std::vector<ConstraintDomain> domains;
    std::vector<std::set<Vertex>> selections;
    std::vector<SlotRule> slots;
    std::vector<ModeRule> modes;
    std::map<std::string, std::size_t, std::less<>> slotIndex;
    std::vector<Context> contexts;
    Candidates possible;
    std::vector<ChangedOption> changes;
    std::size_t theme = Missing, mode = Missing, revision = 0, lastDomains = 0, lastPasses = 0;
};

ConstraintSession::Model::Model(const Graph& graph) : graph(graph) {
    for (const auto& axis : graph.dimensions) {
        axes.emplace(axis.axis, &axis);
        names.emplace(axis.name, &axis);
    }
    for (const auto& axis : graph.dimensions) {
        if (IsProperty(axis)) continue;
        const auto domain = AddDomain(axis);
        if (IsSlot(axis)) {
            slotIndex.emplace(axis.name.substr(SlotPrefix.size()), slots.size());
            slots.push_back({domain, {}});
        }
        if (axis.name == "catalog.theme") theme = domain;
        if (axis.name == "outfits.mode") mode = domain;
    }
    BuildOutfits();
    for (std::size_t i = 0; i < domains.size(); ++i) {
        if (domains[i].scope.slot == Missing && !IsSlot(Axis(i))) EvaluatePlain(i);
    }
    EvaluateOutfits();
    changes.clear();
}

std::size_t ConstraintSession::Model::AddDomain(const Dimension& axis, Vertex slot) {
    const auto index = domains.size();
    domainIndex.emplace(std::pair{axis.axis, slot}, index);
    domains.push_back({{axis.axis, slot}, OptionState::Available, {}, {}, {}});
    selections.emplace_back();
    return index;
}

ConstraintKind ConstraintSession::Kind(std::size_t domain) const {
    if (domain == model_->mode) return ConstraintKind::Mode;
    if (domain == model_->theme) return ConstraintKind::Theme;
    if (model_->domains.at(domain).scope.slot != Missing) return ConstraintKind::Property;
    const auto& axis = model_->Axis(domain);
    if (IsSlot(axis)) return ConstraintKind::Piece;
    if (axis.name == "prefabs.selection") return ConstraintKind::Action;
    return ConstraintKind::Independent;
}

bool ConstraintSession::Multiple(std::size_t domain) const { return model_->Axis(domain).multiple; }

std::optional<std::string_view> ConstraintSession::ExclusionSlot(std::size_t domain, Vertex value) const {
    if (!Multiple(domain) || !model_->Axis(domain).name.starts_with("catalog.")) return std::nullopt;
    const auto group = Child(model_->graph, value, "slot");
    if (group == Missing || model_->graph.At(group).type != "string") return std::nullopt;
    return Value(model_->graph, group);
}

std::optional<bool> ConstraintSession::ModeIncludes(Vertex mode, std::size_t domain) const {
    const auto rule = std::ranges::find(model_->modes, mode, &ModeRule::mode);
    if (rule == model_->modes.end()) return std::nullopt;
    const auto scope = model_->domains.at(domain).scope;
    return std::ranges::any_of(rule->slots, [&](std::size_t slot) {
        const auto pieceDomain = model_->slots[slot].domain;
        return pieceDomain == domain || model_->domains[pieceDomain].scope.axis == scope.slot;
    });
}

OptionState ConstraintSession::PieceOffer(std::size_t domain, Vertex piece, Vertex theme) const {
    const auto slot = std::ranges::find(model_->slots, domain, &SlotRule::domain);
    const auto& rule = slot->pieces.at(piece);
    if (rule.theme == Missing) return OptionState::Available;
    if (rule.requiredTheme == Missing || theme == Missing) return OptionState::Unknown;
    return theme == rule.requiredTheme ? OptionState::Available : OptionState::Blocked;
}

bool ConstraintSession::HasUnmodeledFallback(Vertex mode) const {
    if (ChoiceKey(model_->graph, mode) != "pieces") return false;
    const auto isNone = [&](std::string_view name) {
        const auto slot = model_->slotIndex.find(name);
        if (slot == model_->slotIndex.end()) return false;
        const auto& selected = model_->selections[model_->slots[slot->second].domain];
        return selected.size() == 1 && ChoiceKey(model_->graph, *selected.begin()) == "none";
    };
    return isNone("top") && isNone("underTop");
}

OutfitProfiles ConstraintSession::Profiles() const {
    OutfitProfiles result;
    const auto& m = *model_;
    if (m.mode == Missing || m.selections[m.mode].size() != 1 || m.contexts.size() != m.slots.size())
        return result;
    const auto mode = *m.selections[m.mode].begin();
    const auto modeRule = std::ranges::find(m.modes, mode, &ModeRule::mode);
    if (modeRule == m.modes.end() || HasUnmodeledFallback(mode)) return result;

    const auto family = m.graph.ids.find("outfits#/k:modesty");
    if (family == m.graph.ids.end()) return result;
    const auto piecesMode = ChoiceKey(m.graph, mode) == "pieces";
    result.complete = true;
    bool relaxed = false;
    for (const auto& slot : m.slots) {
        const auto& domain = m.domains[slot.domain];
        if (domain.applicability == OptionState::Inapplicable) continue;
        const auto& selected = m.selections[slot.domain];
        if (domain.applicability != OptionState::Available || selected.size() != 1) {
            result.complete = false;
            continue;
        }
        const auto piece = *selected.begin();
        const auto option = std::ranges::find(domain.options, piece, &EvaluatedOption::value);
        if (option->state != OptionState::Available) {
            result.complete = false;
            continue;
        }
        relaxed |= Value(m.graph, Child(m.graph, piece, "relaxed")) == "true";
        // The consumer applies explicit profiles to base garments. In ready
        // and dress modes the mode declaration names the base garment slot.
        const auto name = m.Axis(slot.domain).name.substr(SlotPrefix.size());
        const auto eligible = piecesMode
            ? name == "top" || name == "outer" || name == "bottom" || name == "underTop" || name == "underBottom"
            : m.slots[modeRule->main].domain == slot.domain;
        if (!eligible) continue;
        const auto declaration = Child(m.graph, piece, "modestyProfile");
        if (declaration != Missing) {
            const auto profile = Child(m.graph, family->second, Value(m.graph, declaration));
            if (profile == Missing) result.complete = false;
            else result.garments.push_back({domain.scope.axis, piece, declaration, profile});
        }
    }
    if (result.complete && result.garments.empty()) {
        const auto legacy = Child(m.graph, family->second, relaxed ? "relaxed" : "default");
        if (legacy == Missing) result.complete = false;
        else result.legacy = legacy;
    }
    return result;
}

void ConstraintSession::Model::BuildOutfits() {
    for (auto& slot : slots) {
        const auto& axis = Axis(slot.domain);
        const auto inherited = Child(graph, axis.axis, "props");
        for (const auto vertex : axis.choices) {
            PieceRule piece{vertex, Child(graph, vertex, "theme"), Missing, Child(graph, vertex, "legs"), {}, {}, {}};
            if (piece.theme != Missing && theme != Missing)
                piece.requiredTheme = Resolve(graph, Axis(theme), Value(graph, piece.theme));
            if (const auto covers = Child(graph, vertex, "covers"); covers != Missing) {
                for (const auto entry : graph.At(covers).children) {
                    const auto target = slotIndex.find(Value(graph, entry));
                    if (target != slotIndex.end()) piece.covers.emplace(target->second, entry);
                }
            }
            for (const auto props : {inherited, Child(graph, vertex, "props")}) {
                if (props == Missing) continue;
                for (const auto rule : graph.At(props).children) {
                    const auto property = names.find("outfits.property." + Member(graph.At(rule)));
                    if (property == names.end()) continue;
                    const auto& def = *property->second;
                    if (graph.At(rule).type == "null") {
                        piece.properties.erase(def.axis);
                        piece.removals[def.axis] = rule;
                        continue;
                    }
                    auto suggestion = Child(graph, rule, "default");
                    if (suggestion == Missing) suggestion = Child(graph, def.axis, "default");
                    piece.properties[def.axis] = {rule, Child(graph, rule, "allow"), Child(graph, rule, "fixed"), suggestion};
                    piece.removals.erase(def.axis);
                }
            }
            slot.pieces.emplace(vertex, std::move(piece));
        }
        std::set<Vertex> properties;
        for (const auto& [_, piece] : slot.pieces)
            for (const auto& [axisId, rule] : piece.properties) properties.insert(axisId);
        for (const auto axisId : properties) AddDomain(*axes.at(axisId), axis.axis);
    }
    if (mode == Missing) return;
    for (const auto vertex : Axis(mode).choices) {
        const auto membership = Child(graph, vertex, "slots");
        const auto main = slotIndex.find(Value(graph, Child(graph, vertex, "main")));
        if (membership == Missing || main == slotIndex.end()) continue;
        ModeRule rule{vertex, membership, {}, main->second};
        for (const auto entry : graph.At(membership).children) {
            const auto id = slotIndex.find(Value(graph, entry));
            if (id != slotIndex.end()) rule.slots.push_back(id->second);
        }
        modes.push_back(std::move(rule));
    }
}

ConstraintDomain ConstraintSession::Model::Draft(std::size_t index, Context context) const {
    ConstraintDomain result{domains[index].scope, context.state, {}, std::move(context.reason), {}};
    result.options.reserve(Axis(index).choices.size());
    for (const auto value : Axis(index).choices)
        result.options.push_back({value, result.applicability, selections[index].contains(value), {}});
    return result;
}

void ConstraintSession::Model::Save(std::size_t index, ConstraintDomain result) {
    ++lastDomains;
    auto& previous = domains[index];
    for (std::size_t i = 0; i < result.options.size(); ++i) {
        const auto& option = result.options[i];
        if (previous.options.empty() || previous.options[i].state != option.state ||
            previous.options[i].selected != option.selected) changes.push_back({index, option.value, option.state});
    }
    previous = std::move(result);
}

void ConstraintSession::Model::SelectionLimits(std::size_t index, ConstraintDomain& result) const {
    if (result.applicability != OptionState::Available || selections[index].empty()) return;
    const auto& chosen = selections[index];
    if (!Axis(index).multiple) {
        const std::vector<Vertex> values(chosen.begin(), chosen.end());
        const auto reason = Reason(RuleRole::Required, result.scope.axis, "This scope allows one selected value", values);
        for (auto& option : result.options) {
            if (option.state != OptionState::Blocked && (chosen.size() > 1 || !option.selected)) {
                option.state = OptionState::Blocked;
                option.reason = reason;
            }
        }
        return;
    }
    if (!Axis(index).name.starts_with("catalog.")) return;
    for (auto& option : result.options) {
        const auto group = Child(graph, option.value, "slot");
        if (group == Missing || graph.At(group).type != "string") continue;
        std::vector<Vertex> conflicting;
        for (const auto selected : chosen) {
            const auto peer = Child(graph, selected, "slot");
            if (selected != option.value && peer != Missing && graph.At(peer).type == "string" &&
                Value(graph, group) == Value(graph, peer)) conflicting.push_back(selected);
        }
        if (!conflicting.empty()) {
            option.state = OptionState::Blocked;
            option.reason = Reason(RuleRole::Required, group, "The picker allows one option in this exclusion slot",
                                   std::move(conflicting));
        }
    }
}

void ConstraintSession::Model::EvaluatePlain(std::size_t index) {
    auto result = Draft(index);
    SelectionLimits(index, result);
    if (const auto declaration = Child(graph, result.scope.axis, "default"); declaration != Missing)
        result.suggestion = Reason(RuleRole::DefaultValue, declaration, "Declared catalog default");
    Save(index, std::move(result));
}
Candidates ConstraintSession::Model::PossiblePieces(const std::vector<Vertex>& themes) const {
    Candidates result(slots.size());
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& slot = slots[i];
        const auto offered = [&](const PieceRule& piece) {
            return piece.theme == Missing || piece.requiredTheme == Missing ||
                std::ranges::find(themes, piece.requiredTheme) != themes.end();
        };
        const auto& selected = selections[slot.domain];
        for (const auto& [id, piece] : slot.pieces)
            if ((selected.empty() || selected.contains(id)) && offered(piece)) result[i].push_back(&piece);
        // A conflicting selection stays in the draft. Any possible replacement
        // is relevant to dependent applicability until the conflict is resolved.
        if (result[i].empty()) for (const auto& [_, piece] : slot.pieces) {
            if (offered(piece)) result[i].push_back(&piece);
        }
    }
    return result;
}

Context ConstraintSession::Model::InMode(const ModeRule& rule, std::size_t target, const Candidates& possible) const {
    if (std::ranges::find(rule.slots, target) == rule.slots.end()) {
        return {OptionState::Inapplicable, Reason(RuleRole::Applicability, rule.membership,
            "The outfit mode excludes this slot", {rule.mode})};
    }
    bool maybeCovered = false;
    std::optional<ConstraintReason> covering;
    // The consumer counts coverage from all pieces in the mode, even those
    // whose slots are themselves covered.
    for (const auto slot : rule.slots) {
        const auto& choices = possible[slot];
        std::vector<const PieceRule*> cover;
        for (const auto* piece : choices) if (piece->covers.contains(target)) cover.push_back(piece);
        if (choices.empty()) maybeCovered = true;
        if (cover.empty()) continue;
        auto reason = Reason(RuleRole::Applicability, cover.front()->covers.at(target),
            "A piece in this mode covers the slot", {cover.front()->piece, rule.mode});
        if (cover.size() == choices.size()) return {OptionState::Inapplicable, std::move(reason)};
        maybeCovered = true;
        covering = std::move(reason);
    }
    if (const auto legs = slotIndex.find("legs"); legs != slotIndex.end() && target == legs->second) {
        bool visible = false, hidden = false, mainMayRemain = true;
        const PieceRule* lastMain = nullptr;
        const auto examine = [&](const PieceRule& piece) {
            lastMain = &piece;
            const bool exposed = Value(graph, piece.legs) == "true";
            visible |= exposed;
            hidden |= !exposed;
        };
        // The first piece in mode order covering the main slot supplies the legs flag.
        for (const auto slot : rule.slots) {
            if (!mainMayRemain) break;
            const auto& choices = possible[slot];
            std::size_t coveringMain = 0;
            for (const auto* piece : choices) if (piece->covers.contains(rule.main)) {
                ++coveringMain;
                examine(*piece);
            }
            mainMayRemain = choices.empty() || coveringMain != choices.size();
        }
        if (mainMayRemain) for (const auto* piece : possible[rule.main]) examine(*piece);
        if (!visible && hidden && lastMain) return {OptionState::Inapplicable,
            Reason(RuleRole::Applicability, lastMain->legs == Missing ? lastMain->piece : lastMain->legs,
                   "The effective main piece does not expose the legs", {lastMain->piece, rule.mode})};
        if (!visible || hidden) maybeCovered = true;
    }
    if (maybeCovered) {
        if (!covering) covering = Reason(RuleRole::Applicability, rule.membership, "Slot visibility depends on other pieces", {rule.mode});
        return {OptionState::Unknown, std::move(covering)};
    }
    return {};
}

void ConstraintSession::Model::Contexts(const std::vector<Vertex>& themes) {
    possible = PossiblePieces(themes);
    contexts.clear();
    for (std::size_t i = 0; i < slots.size(); ++i) {
        std::optional<Context> combined;
        for (const auto& rule : modes) {
            if (!selections[mode].empty() && !selections[mode].contains(rule.mode)) continue;
            auto row = InMode(rule, i, possible);
            if (!combined) combined = std::move(row);
            else if (combined->state != row.state) combined = Context{OptionState::Unknown,
                Reason(RuleRole::Applicability, Axis(mode).axis, "Slot applicability depends on the outfit mode")};
        }
        contexts.push_back(combined.value_or(Context{OptionState::Unknown, {}}));
    }
}

void ConstraintSession::Model::EvaluateProperty(std::size_t index) {
    const auto scope = domains[index].scope;
    const auto& axis = Axis(index);
    const auto slot = slotIndex.at(axes.at(scope.slot)->name.substr(SlotPrefix.size()));
    if (slot >= contexts.size()) {
        Save(index, Draft(index, {OptionState::Unknown, {}}));
        return;
    }
    auto context = contexts[slot];
    const auto& selected = selections[slots[slot].domain];
    const auto& candidates = possible[slot];
    const auto* piece = candidates.size() == 1 && (selected.empty() || selected.contains(candidates.front()->piece))
        ? candidates.front() : nullptr;
    const PropertyRule* rule = nullptr;
    if (context.state == OptionState::Available) {
        const auto top = slotIndex.find("top");
        const bool mayFallback = piece && axes.at(scope.slot)->name == "outfits.slot.underTop" &&
            ChoiceKey(graph, piece->piece) == "none" && top != slotIndex.end() &&
            std::ranges::any_of(possible[top->second], [&](const PieceRule* candidate) {
                return ChoiceKey(graph, candidate->piece) == "none";
            });
        if (mayFallback) {
            context = {OptionState::Unknown, Reason(RuleRole::Applicability, piece->piece,
                "The concrete consumer may supply its under-top fallback")};
        } else if (!piece) {
            context = {OptionState::Unknown, Reason(RuleRole::Applicability, scope.slot,
                "The effective property depends on the piece selected in this slot")};
        } else if (const auto property = piece->properties.find(scope.axis); property != piece->properties.end()) {
            rule = &property->second;
            context.reason = Reason(RuleRole::Applicability, rule->source, "Effective property declaration", {piece->piece});
        } else {
            const auto removal = piece->removals.find(scope.axis);
            context = {OptionState::Inapplicable, Reason(RuleRole::Applicability,
                removal == piece->removals.end() ? piece->piece : removal->second,
                "This piece does not offer the property", {piece->piece})};
        }
    }
    auto result = Draft(index, std::move(context));
    if (rule) {
        for (auto& option : result.options) {
            if (rule->fixed != Missing && ChoiceKey(graph, option.value) != Value(graph, rule->fixed)) {
                option.state = OptionState::Blocked;
                option.reason = Reason(RuleRole::Required, rule->fixed, "The piece fixes this property", {piece->piece});
            } else if (rule->fixed == Missing && rule->allow != Missing && std::ranges::none_of(
                graph.At(rule->allow).children, [&](Vertex entry) { return Value(graph, entry) == ChoiceKey(graph, option.value); })) {
                option.state = OptionState::Blocked;
                option.reason = Reason(RuleRole::Required, rule->allow, "The effective allow list excludes this value",
                                       {piece->piece});
            }
        }
        if (rule->suggested != Missing && rule->fixed == Missing) {
            auto value = Value(graph, rule->suggested);
            const auto reference = value.starts_with('@');
            if (reference) {
                const auto ref = names.find("catalog." + std::string(value.substr(1)));
                value = {};
                if (ref != names.end()) {
                    const auto domain = domainIndex.at({ref->second->axis, Missing});
                    if (selections[domain].size() == 1) value = ChoiceKey(graph, *selections[domain].begin());
                }
            }
            const auto choice = value.empty() ? Missing : Resolve(graph, axis, value);
            const auto available = std::ranges::find_if(result.options, [&](const EvaluatedOption& option) {
                return option.value == choice && option.state == OptionState::Available;
            });
            result.suggestion = Reason(RuleRole::DefaultValue, rule->suggested,
                reference ? "Optional default reference to a catalog value" : "Optional property default",
                available == result.options.end() ? std::vector<Vertex>{} : std::vector<Vertex>{choice});
        }
    }
    SelectionLimits(index, result);
    Save(index, std::move(result));
}

void ConstraintSession::Model::EvaluateOutfits() {
    if (slots.empty() || mode == Missing || theme == Missing) {
        for (std::size_t i = 0; i < domains.size(); ++i)
            if (IsSlot(Axis(i)) || domains[i].scope.slot != Missing) Save(i, Draft(i, {OptionState::Unknown, {}}));
        return;
    }
    const auto& chosenTheme = selections[theme];
    auto possibleThemes = chosenTheme.size() == 1 ? std::vector<Vertex>{*chosenTheme.begin()} : Axis(theme).choices;
    std::map<Vertex, const PieceRule*> requirements;
    std::vector<Vertex> effectiveThemes;
    // Retraction restarts this component from explicit inputs. Each forward pass
    // removes theme values, so the piece/theme dependency reaches a fixed point.
    do {
        ++lastPasses;
        Contexts(possibleThemes);
        for (std::size_t s = 0; s < slots.size(); ++s) {
            const auto& slot = slots[s];
            const auto& selected = selections[slot.domain];
            if (contexts[s].state != OptionState::Available || selected.size() != 1) continue;
            const auto& piece = slot.pieces.at(*selected.begin());
            if (piece.requiredTheme != Missing) requirements.emplace(piece.piece, &piece);
        }
        effectiveThemes = possibleThemes;
        std::erase_if(effectiveThemes, [&](Vertex value) {
            return std::ranges::any_of(requirements, [&](const auto& entry) {
                return entry.second->requiredTheme != value;
            });
        });
        if (effectiveThemes.empty() || effectiveThemes == possibleThemes) break;
        possibleThemes = effectiveThemes;
    } while (true);

    auto themed = Draft(theme);
    if (const auto declaration = Child(graph, themed.scope.axis, "default"); declaration != Missing)
        themed.suggestion = Reason(RuleRole::DefaultValue, declaration, "Declared catalog default");
    SelectionLimits(theme, themed);
    for (auto& option : themed.options) {
        const auto violation = std::ranges::find_if(requirements, [&](const auto& entry) {
            return entry.second->requiredTheme != option.value;
        });
        if (violation != requirements.end()) {
            const auto& piece = *violation->second;
            option.state = OptionState::Blocked;
            option.reason = Reason(RuleRole::Applicability, piece.theme, "The active selected piece requires its declared theme",
                                   {piece.piece, piece.requiredTheme});
        }
    }
    Save(theme, std::move(themed));
    EvaluatePlain(mode);
    for (std::size_t s = 0; s < slots.size(); ++s) {
        const auto& slot = slots[s];
        auto result = Draft(slot.domain, contexts[s]);
        if (result.applicability == OptionState::Available) for (auto& option : result.options) {
            const auto& piece = slot.pieces.at(option.value);
            if (piece.theme == Missing) continue;
            std::vector<Vertex> evidence{piece.piece};
            if (piece.requiredTheme != Missing) evidence.push_back(piece.requiredTheme);
            evidence.insert(evidence.end(), chosenTheme.begin(), chosenTheme.end());
            if (piece.requiredTheme == Missing || effectiveThemes.empty()) option.state = OptionState::Unknown;
            else if (std::ranges::find(effectiveThemes, piece.requiredTheme) == effectiveThemes.end())
                option.state = OptionState::Blocked;
            else if (effectiveThemes.size() != 1) option.state = OptionState::Unknown;
            if (effectiveThemes.empty() && chosenTheme.size() == 1 && piece.requiredTheme != Missing &&
                piece.requiredTheme != *chosenTheme.begin()) option.state = OptionState::Blocked;
            if (option.state != OptionState::Available) option.reason = Reason(RuleRole::Applicability,
                piece.theme, "This piece is offered only when its declared theme applies", std::move(evidence));
        }
        SelectionLimits(slot.domain, result);
        Save(slot.domain, std::move(result));
    }
    for (std::size_t i = 0; i < domains.size(); ++i)
        if (domains[i].scope.slot != Missing) EvaluateProperty(i);
}

ConstraintSession::ConstraintSession(const Graph& graph) : model_(std::make_unique<Model>(graph)) {}
ConstraintSession::~ConstraintSession() = default;
std::span<const ConstraintDomain> ConstraintSession::Domains() const { return model_->domains; }
std::span<const ChangedOption> ConstraintSession::Changes() const { return model_->changes; }
std::size_t ConstraintSession::Revision() const { return model_->revision; }
std::size_t ConstraintSession::LastPasses() const { return model_->lastPasses; }
std::size_t ConstraintSession::LastDomains() const { return model_->lastDomains; }

std::optional<std::size_t> ConstraintSession::Find(ConstraintScope scope) const {
    const auto it = model_->domainIndex.find({scope.axis, scope.slot});
    return it == model_->domainIndex.end() ? std::nullopt : std::optional(it->second);
}

bool ConstraintSession::Toggle(std::size_t domain, Vertex option) {
    if (domain >= model_->domains.size()) return false;
    const auto& axis = model_->Axis(domain);
    if (std::ranges::find(axis.choices, option) == axis.choices.end()) return false;
    auto& selected = model_->selections[domain];
    if (!selected.erase(option)) selected.insert(option);
    ++model_->revision;
    model_->changes.clear();
    model_->lastDomains = model_->lastPasses = 0;
    if (domain == model_->mode || domain == model_->theme || IsSlot(axis)) model_->EvaluateOutfits();
    else if (model_->domains[domain].scope.slot != Missing) model_->EvaluateProperty(domain);
    else {
        model_->EvaluatePlain(domain);
        const auto ref = axis.name.starts_with("catalog.") ? "@" + axis.name.substr(8) : std::string{};
        if (!ref.empty()) for (std::size_t i = 0; i < model_->domains.size(); ++i) {
            const auto& candidate = model_->domains[i];
            if (candidate.scope.slot != Missing && candidate.suggestion &&
                Value(model_->graph, candidate.suggestion->declaration) == ref) model_->EvaluateProperty(i);
        }
    }
    return true;
}

std::size_t ConstraintSession::ConflictCount() const {
    std::size_t count = 0;
    for (const auto& domain : model_->domains)
        count += std::ranges::count_if(domain.options, [](const auto& option) {
            return option.selected && option.state == OptionState::Blocked;
        });
    return count;
}
}  // namespace explorer
