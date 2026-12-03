#include "SceneModel.hpp"
#include "StudioSceneContext.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <set>
#include <stdexcept>

namespace explorer {
namespace {
using J = SceneJson;
using namespace std::string_literals;
using namespace std::string_view_literals;
const J EmptyObject = J::object(), EmptyArray = J::array(), Null;
constexpr std::string_view Version = "catgirl.scene-draft/1";
constexpr std::string_view SceneOwner = "$scene";
constexpr std::string_view PreviousCatalogRef = "sha256:0e8faedfe1d6f5a5ac3aba7440940c8c35e4b55cb320d720a81d0a4e12cc8bcf";
constexpr std::string_view Studio251CatalogRef = "sha256:06d7d284938c7115796d4ff76045318b692bd0d4c303eadba8e32e99430a667e";
constexpr std::string_view NotSet = "notset";
constexpr std::array BodyFields{"height"sv, "build"sv, "proportions"sv, "bustSize"sv, "gluteSize"sv,
    "hipWidth"sv, "waistShape"sv, "thighThickness"sv, "muscleDefinition"sv, "shoulderWidth"sv, "legProportion"sv};

bool IsBody(std::string_view field) {
    return std::ranges::find(BodyFields, field) != BodyFields.end();
}

bool IsHexColor(std::string_view value) {
    return value.size() == 7 && value.front() == '#' && std::ranges::all_of(value.substr(1), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

bool IsWink(std::string_view expression) {
    return expression == "wink" || expression == "elegant-wink" || expression == "exp2-amused-wink";
}

const J& Get(const J& parent, std::string_view field, const J& fallback = Null) {
    const auto found = parent.find(std::string(field));
    return found == parent.end() ? fallback : *found;
}

std::string Str(const J& parent, std::string_view field) {
    const auto& value = Get(parent, field);
    return value.is_string() ? value.get<std::string>() : std::string{};
}

void Require(bool ok, std::string_view message) {
    if (!ok) throw std::invalid_argument(std::string(message));
}

bool IsId(std::string_view value) {
    const auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    return !value.empty() && alnum(value.front()) && std::ranges::all_of(value, [&](char c) {
        return alnum(c) || c == '.' || c == '_' || c == ':' || c == '-';
    });
}

bool Has(const J& values, const J& value) { return std::ranges::find(values, value) != values.end(); }

std::string FieldPath(std::string_view field) {
    if (field.starts_with("attributes.") || field.starts_with("action.") || field.starts_with("pose.") ||
        field == "outfit" || field == "outfit.mode" || field.starts_with("outfit.slots.")) return std::string(field);
    if (!field.starts_with("outfit.")) return "attributes." + std::string(field);
    const auto tail = field.substr(7);
    const auto split = tail.find('.');
    if (split == std::string_view::npos) return "outfit.slots." + std::string(tail) + ".pieceId";
    return "outfit.slots." + std::string(tail.substr(0, split)) + ".properties." + std::string(tail.substr(split + 1));
}

bool Locked(const J& owner, std::string_view field) {
    for (const auto& lock : Get(owner, "locks", EmptyArray)) {
        const auto path = FieldPath(lock.get<std::string>());
        if (field == path || field.starts_with(path + ".") || path.starts_with(std::string(field) + ".")) return true;
    }
    return false;
}

std::string FoldAlias(std::string_view value) {
    constexpr std::string_view spaces = " \t\r\n";
    const auto start = value.find_first_not_of(spaces);
    if (start == std::string_view::npos) return {};
    std::string folded(value.substr(start, value.find_last_not_of(spaces) - start + 1));
    for (auto& c : folded) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 'a' - 'A');
    return folded;
}

const J& FindId(const J& list, std::string_view value) {
    const auto item = std::ranges::find_if(list, [&](const J& row) { return Str(row, "id") == value; });
    return item == list.end() ? Null : *item;
}

J PathValue(const J& owner, std::string_view path) {
    const auto split = path.find('.');
    if (split == std::string_view::npos) return Get(owner, path);
    return PathValue(Get(owner, path.substr(0, split)), path.substr(split + 1));
}

void Put(J& owner, std::string_view path, J value) {
    const auto split = path.find('.');
    if (split == std::string_view::npos) owner[std::string(path)] = std::move(value);
    else Put(owner[std::string(path.substr(0, split))], path.substr(split + 1), std::move(value));
}

void CheckStrings(const J& list, std::string_view message) {
    Require(list.is_array(), message);
    std::set<std::string> seen;
    for (const auto& item : list)
        Require(item.is_string() && !item.get_ref<const std::string&>().empty() &&
                seen.insert(item.get<std::string>()).second, message);
}

void CheckAttributes(const J& object) {
    Require(object.is_object(), "Expected attributes by field");
    for (const auto& value : object) {
        if (value.is_array()) CheckStrings(value, "Expected unique choice values");
        else Require(value.is_string(), "Expected a string choice");
    }
}

void CheckOwner(const J& owner) {
    Require(owner.is_object(), "Expected a scene or character object");
    CheckAttributes(Get(owner, "attributes", EmptyObject));
    CheckStrings(Get(owner, "locks", EmptyArray), "Expected unique lock paths");
}

void Diagnostic(J& result, std::string_view code, std::string_view owner, std::string_view field, std::string_view state) {
    result["diagnostics"].push_back({{"code", code}, {"owner", owner}, {"field", field}, {"state", state}});
}

struct SelectionField {
    std::string field, axis, slot;
    J value;
};

std::vector<SelectionField> Selections(const J& owner, bool scene) {
    std::vector<SelectionField> result;
    for (const auto& row : Get(owner, "attributes", EmptyObject).items())
        result.push_back({"attributes." + row.key(), row.key(), {}, row.value()});
    if (scene) return result;
    const auto& outfit = Get(owner, "outfit", EmptyObject);
    if (outfit.contains("mode")) result.push_back({"outfit.mode", "outfits.mode", {}, outfit.at("mode")});
    for (const auto& row : Get(outfit, "slots", EmptyObject).items()) {
        const auto path = "outfit.slots." + row.key();
        if (row.value().contains("pieceId"))
            result.push_back({path + ".pieceId", "outfits.slot." + row.key(), {}, row.value().at("pieceId")});
        for (const auto& prop : Get(row.value(), "properties", EmptyObject).items())
            result.push_back({path + ".properties." + prop.key(), "outfits.property." + prop.key(), row.key(), prop.value()});
    }
    if (const auto& pose = Get(Get(owner, "pose"), "prefabId"); !pose.is_null())
        result.push_back({"pose.prefabId", "prefabs.selection", {}, pose});
    return result;
}
}  // namespace

SceneJson ReadSceneJson(const std::filesystem::path& path) {
    if (std::filesystem::file_size(path) > 16 * 1024 * 1024)
        throw std::invalid_argument("Scene input is over 16 MiB");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open scene JSON");
    std::vector<std::set<std::string>> members;
    return J::parse(input, [&](int depth, J::parse_event_t event, J& parsed) {
        Require(depth <= 64, "Scene JSON nesting exceeds the supported depth");
        if (event == J::parse_event_t::object_start) members.emplace_back();
        if (event == J::parse_event_t::key)
            Require(members.back().insert(parsed.get<std::string>()).second, "Duplicate JSON member");
        if (event == J::parse_event_t::object_end) members.pop_back();
        return true;
    });
}

SceneModel::SceneModel(const Graph& graph, const J& rules, std::string catalogRef, SceneBudget budget)
    : graph_(graph), rules_(rules), catalogRef_(std::move(catalogRef)), budget_(budget) {
    Require(Str(rules, "schemaVersion") == "catgirl.scene-catalog/1", "Unsupported scene catalog");
    for (const auto& axis : graph.dimensions) axes_.emplace(axis.name, &axis);
    for (const auto& axis : graph.dimensions)
        if (axis.name.starts_with("catalog."))
            Require(rules.at("fieldScopes").contains(axis.name.substr(8)), "Catalog variable missing its scene scope");
}

const Dimension* SceneModel::Axis(std::string_view field) const {
    auto axis = axes_.find(field);
    if (axis == axes_.end()) axis = axes_.find("catalog." + std::string(field));
    if (axis == axes_.end()) axis = axes_.find("scene." + std::string(field));
    return axis == axes_.end() ? nullptr : axis->second;
}

std::optional<Vertex> SceneModel::Choice(const Dimension& axis, const J& value) const {
    if (!value.is_string()) return {};
    const auto key = value.get_ref<const std::string&>();
    std::optional<Vertex> result;
    for (const auto vertex : axis.choices) {
        const auto& node = graph_.At(vertex);
        if (node.id != key && (node.sourceId.empty() ? node.value : node.sourceId) != key) continue;
        if (result) return {};
        result = vertex;
    }
    return result;
}

std::string SceneModel::SourceChoice(std::string_view field, const J& value) const {
    const auto* axis = Axis(field);
    const auto option = axis ? Choice(*axis, value) : std::nullopt;
    if (!option) return {};
    const auto& node = graph_.At(*option);
    return node.sourceId.empty() ? node.value : node.sourceId;
}

std::string SceneModel::DefaultChoice(std::string_view field) const {
    const auto* axis = Axis(field);
    if (!axis) return {};
    const auto declaration = graph_.ids.find(graph_.At(axis->axis).id + "/k:default");
    return declaration == graph_.ids.end() ? std::string{} : graph_.At(declaration->second).value;
}

bool SceneModel::SceneOnly(std::string_view field) const {
    const auto* axis = Axis(field);
    if (!axis) return false;
    const auto declaration = graph_.ids.find(graph_.At(axis->axis).id + "/k:sceneOnly");
    return declaration != graph_.ids.end() && graph_.At(declaration->second).value == "true";
}

bool SceneModel::CanRebase(const J& draft) const {
    return catalogRef_ == Studio251CatalogRef && Str(draft, "catalogRef") == PreviousCatalogRef;
}

J SceneModel::Rebase(const J& draft) const {
    Validate(draft);
    auto updated = draft;
    if (CanRebase(draft)) updated["catalogRef"] = catalogRef_;
    return updated;
}

void SceneModel::Validate(const J& draft) const {
    Require(draft.is_object() && Str(draft, "schemaVersion") == Version && !draft.contains("characterCount"),
            "Invalid scene draft version or derived character count");
    const auto ref = Str(draft, "catalogRef");
    Require(ref.size() == 71 && ref.starts_with("sha256:") &&
            std::ranges::all_of(std::string_view(ref).substr(7), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            }), "Invalid catalog digest");
    const auto& characters = draft.at("characters");
    const auto& active = draft.at("activeCharacterIds");
    const auto& interactions = draft.at("interactions");
    Require(characters.is_object() && characters.size() <= budget_.characters, "Character map exceeds the configured budget");
    Require(interactions.is_array() && interactions.size() <= budget_.interactions, "Interactions exceed the configured budget");
    CheckStrings(active, "Active character IDs must be unique");
    for (const auto& id : active) Require(characters.contains(id.get<std::string>()), "Unknown active character ID");
    CheckOwner(draft.at("scene"));
    const auto& targets = Get(draft.at("scene"), "targets", EmptyObject);
    Require(targets.is_object(), "Target map must be an object");
    for (const auto& target : targets) {
        const auto kind = Str(target, "kind");
        Require((kind == "scene" && !target.contains("id")) ||
                ((kind == "character" || kind == "interaction") && IsId(Str(target, "id"))),
                "Invalid scene target");
    }
    for (const auto& row : characters.items()) {
        Require(IsId(row.key()), "Invalid character ID");
        CheckOwner(row.value());
        const auto& owner = row.value();
        Require(!owner.contains("alias") || owner.at("alias").is_string(), "Alias must be literal text");
        const auto& outfit = Get(owner, "outfit", EmptyObject);
        const auto& slots = Get(outfit, "slots", EmptyObject);
        Require(outfit.is_object() && slots.is_object(), "Invalid outfit or slots");
        Require(!outfit.contains("mode") || outfit.at("mode").is_string(), "Invalid outfit mode");
        for (const auto& slot : slots) {
            Require(slot.is_object() && (!slot.contains("pieceId") || slot.at("pieceId").is_string()), "Invalid outfit slot");
            CheckAttributes(Get(slot, "properties", EmptyObject));
        }
        const auto& pose = Get(owner, "pose", EmptyObject);
        Require(pose.is_object() && (!pose.contains("prefabId") || pose.at("prefabId").is_string()), "Invalid pose");
        const auto& action = Get(owner, "action", EmptyObject);
        Require(action.is_object(), "Invalid character action");
        for (const auto key : {"actionId", "action2Id"}) {
            const auto& v = Get(action, key);
            Require(v.is_null() || v.is_string(), "Invalid action ID");
        }
        const auto& retained = Get(action, "retainedAction2", EmptyObject);
        Require(retained.is_object() && std::ranges::all_of(retained, [](const J& v) { return v.is_string(); }),
                "Invalid retained complements");
    }
    std::set<std::string> interactionIds;
    for (const auto& row : interactions) {
        const auto id = Str(row, "id"), src = Str(row, "sourceId"), dst = Str(row, "targetId");
        Require(IsId(id) && interactionIds.insert(id).second, "Interaction IDs must be valid and unique");
        Require(IsId(src) && IsId(dst) && src != dst, "Interaction endpoints must be distinct IDs");
        Require(row.contains("typeId") && row.at("typeId").is_string(), "Missing interaction type");
        const auto validResponse = [](const J& v) { return v.is_object() && v.contains("typeId") && v.at("typeId").is_string(); };
        Require(!row.contains("response") || validResponse(row.at("response")), "Invalid response");
        const auto& retained = Get(row, "retainedResponses", EmptyObject);
        Require(retained.is_object() && std::ranges::all_of(retained, validResponse), "Invalid retained responses");
    }
    const auto& legacy = Get(draft, "legacy");
    Require(legacy.is_null() || (legacy.is_object() && Get(legacy, "source").is_object() &&
            Get(legacy, "compatibility").is_boolean()), "Invalid legacy adapter state");
}

J SceneModel::Evaluate(const J& draft) const {
    if (CanRebase(draft)) return Evaluate(Rebase(draft));
    Validate(draft);
    const auto& characters = draft.at("characters");
    const auto& activeIds = draft.at("activeCharacterIds");
    const auto& scene = draft.at("scene");
    J result = {{"catalogRef", catalogRef_}, {"effectiveScene", {
            {"scene", J::object()}, {"characters", J::object()}, {"activeCharacterIds", activeIds},
            {"interactions", J::object()}}},
        {"fields", J::array()}, {"diagnostics", J::array()},
        {"counts", {{"canonicalAxes", graph_.dimensions.size()}, {"activeCharacters", activeIds.size()},
            {"storedCharacters", characters.size()}, {"configuredRelations", draft.at("interactions").size()}}}};
    auto& effective = result.at("effectiveScene");
    auto& effectiveCharacters = effective.at("characters");
    auto& effectiveRelations = effective.at("interactions");
    auto& effectiveScene = effective.at("scene");
    const auto scopedBody = [&](const J& owner) {
        return std::ranges::any_of(BodyFields, [&](std::string_view field) {
            const auto value = SourceChoice(field, Get(Get(owner, "attributes"), field));
            return SceneOnly(field) && !value.empty() && value != NotSet;
        });
    };
    const auto legacy = activeIds.size() == 1 && Get(Get(draft, "legacy"), "compatibility") == true &&
        !scopedBody(characters.at(activeIds.front().get<std::string>()));
    result["legacyCompatibility"] = legacy;
    if (draft.at("catalogRef") != catalogRef_) {
        Diagnostic(result, "catalog-revision-mismatch", SceneOwner, "catalogRef", "unknown");
        return result;
    }

    const auto choiceOrDefault = [&](const J& owner, std::string_view field) {
        const auto& raw = Get(Get(owner, "attributes"), field);
        return raw.is_null() ? DefaultChoice(field) : SourceChoice(field, raw);
    };
    const auto background = choiceOrDefault(scene, "background");
    struct ActorPose {
        studio251::PoseVariant variant{};
        bool known = false;
    };
    const auto poseFor = [&](const J& owner) -> ActorPose {
        const auto* axis = Axis("prefabs.selection");
        if (!axis || axis->choices.empty()) return {};
        const auto raw = Get(Get(owner, "pose"), "prefabId");
        const auto prefab = raw.is_null() ? std::optional{axis->choices.front()} : Choice(*axis, raw);
        if (!prefab) return {};
        const auto& node = graph_.At(*prefab);
        const auto pose = graph_.ids.find(node.id + "/k:pose");
        if (pose == graph_.ids.end()) return {};
        const auto& text = graph_.At(pose->second).value;
        const auto field = text == "{{idlePose}}" ? "idlePose"sv : text == "{{mascotPose}}" ? "mascotPose"sv : "prefabId"sv;
        const auto value = field == "prefabId" ? node.sourceId : choiceOrDefault(owner, field);
        if (value.empty()) return {};
        const auto found = std::ranges::find_if(studio251::PoseVariants, [&](const auto& variant) {
            return variant.field == field && variant.option == value;
        });
        const auto variant = found == std::end(studio251::PoseVariants) ? studio251::PoseVariant{} : *found;
        return {variant, true};
    };
    std::map<std::string, ActorPose, std::less<>> poses;
    if (!legacy) for (const auto& id : activeIds) {
        const auto& key = id.get_ref<const std::string&>();
        poses.emplace(key, poseFor(characters.at(key)));
    }

    // Subject resolution is deferred until after the interaction and resource rules.
    const auto subjects = [&](std::string_view field, bool environmentAllowed) -> std::optional<J> {
        const auto& target = Get(Get(scene, "targets"), field);
        const auto kind = Str(target, "kind");
        const auto id = Str(target, "id");
        if (target.is_null()) return activeIds;
        if (kind == "scene") return J::array();
        if (kind == "character" && effectiveCharacters.contains(id)) return J::array({id});
        const auto& relation = Get(effectiveRelations, id);
        if (kind == "interaction" && !relation.is_null()) return J::array({relation.at("sourceId"), relation.at("targetId")});
        if (activeIds.empty() && environmentAllowed) return J::array();
        return std::nullopt;
    };

    const auto emit = [&](std::string_view owner, const SelectionField& field, const Dimension* axis,
                          std::string_view state, const J& applied, const J& canonical, bool locked,
                          std::string_view rule, const J& provenance = Null) {
        J row = {{"owner", owner}, {"field", field.field}, {"selected", field.value}, {"state", state},
                 {"locked", locked}, {"effective", applied}, {"canonicalValues", canonical}, {"rule", rule}};
        if (axis) row["canonicalAxis"] = graph_.At(axis->axis).id;
        if (!provenance.is_null()) row["declaration"] = provenance;
        result["fields"].push_back(std::move(row));
        if (state == "unknown" || state == "conflict") Diagnostic(result, rule, owner, field.field, state);
    };
    const auto evaluatedFields = [&](const J& owner, std::string_view id, J& destination, bool isScene) {
        const auto fields = Selections(owner, isScene);
        ConstraintSession session(graph_);
        struct Prepared {
            const SelectionField* field;
            const Dimension* axis;
            std::optional<std::size_t> domain;
            std::vector<Vertex> choices;
            bool valid;
        };
        std::vector<Prepared> prepared;
        for (const auto& field : fields) {
            const auto* axis = Axis(field.axis);
            const auto& scope = Get(rules_.at("fieldScopes"), field.axis);
            bool valid = axis && (scope.is_null() ? !isScene && !field.field.starts_with("attributes.") :
                                  scope == (isScene ? "scene" : "character"));
            std::optional<std::size_t> domain;
            std::vector<Vertex> values;
            if (valid) {
                const auto* slot = field.slot.empty() ? nullptr : Axis("outfits.slot." + field.slot);
                domain = session.Find({axis->axis, slot ? slot->axis : NoConstraintVertex});
                const auto choices = field.value.is_array() ? field.value : J::array({field.value});
                valid = domain.has_value() && (!field.value.is_array() || axis->multiple);
                for (const auto& item : choices) {
                    if (isScene && field.axis == "sceneAccentColor" && item.is_string() &&
                        IsHexColor(item.get_ref<const std::string&>())) continue;
                    const auto value = Choice(*axis, item);
                    if (!value || std::ranges::find(values, *value) != values.end()) valid = false;
                    else values.push_back(*value);
                }
                if (valid) for (const auto value : values) session.Toggle(*domain, value);
            }
            prepared.push_back({&field, axis, domain, std::move(values), valid});
        }

        const auto species = Get(Get(owner, "attributes"), "species");
        const auto* speciesAxis = Axis("species");
        const auto speciesValue = speciesAxis ? Choice(*speciesAxis, species) : std::nullopt;
        for (const auto& p : prepared) {
            const auto& field = *p.field;
            auto state = p.valid ? "effective"sv : "unknown"sv;
            auto rule = p.valid ? "scope"sv : "unresolved-choice-or-scope"sv;
            J proof;
            J canonical = J::array();
            for (const auto value : p.choices) canonical.push_back(graph_.At(value).id);
            if (p.valid && p.domain) {
                const auto& evaluated = session.Domains()[*p.domain];
                auto optionState = evaluated.applicability;
                const ConstraintReason* reason = evaluated.context ? &*evaluated.context : nullptr;
                for (const auto value : p.choices) {
                    const auto found = std::ranges::find(evaluated.options, value, &EvaluatedOption::value);
                    if (found != evaluated.options.end() && found->state != OptionState::Available) {
                        optionState = found->state;
                        if (found->reason) reason = &*found->reason;
                        if (optionState == OptionState::Blocked) break;
                    }
                }
                if (optionState != OptionState::Available) {
                    state = optionState == OptionState::Inapplicable ? "inapplicable"sv :
                        optionState == OptionState::Blocked ? "conflict"sv : "unknown"sv;
                    rule = "catalog-option-applicability";
                    if (reason && reason->declaration != NoConstraintVertex) proof = graph_.At(reason->declaration).id;
                }
                if (!isScene && (field.axis == "ears" || field.axis == "tail") && !legacy) {
                    if (!speciesValue) {
                        state = "unknown";
                        rule = "species-trait-unresolved";
                    } else {
                        const auto& speciesNode = graph_.At(*speciesValue);
                        const auto traits = graph_.ids.find(speciesNode.id + "/k:traits");
                        const auto text = traits == graph_.ids.end() ? "" : graph_.At(traits->second).value;
                        if ((" " + text + " ").find(" cat ") == std::string::npos) {
                            state = "inapplicable";
                            rule = "species-trait-cat";
                        }
                    }
                }
            }
            const auto option = p.choices.empty() ? std::string{} : graph_.At(p.choices.front()).sourceId;
            if (state == "effective" && !isScene && IsBody(field.axis) && option == NotSet) {
                state = "neutral";
                rule = "body-morphology-unspecified";
            }
            if (state == "effective" && !legacy && !isScene) {
                const auto& pose = poses.at(std::string(id)).variant;
                const auto expression = choiceOrDefault(owner, "expression");
                if (field.axis == "expression" && pose.eyesClosed && IsWink(option)) {
                    destination["actorContext"]["expression"] = "relaxed-smile";
                    state = "inapplicable";
                    rule = "eyes-closed-pose-suppresses-wink";
                }
                if (field.axis == "gaze" && (pose.eyesClosed || expression == "happy" || expression == "asleep" ||
                    (option == "closed" && IsWink(expression)))) {
                    state = "inapplicable";
                    rule = "pose-or-expression-controls-eye-closure";
                }
                if (field.axis == "streamProp" && option == "rgb" && choiceOrDefault(owner, "theme") == "streamer") {
                    state = "inapplicable";
                    rule = "stream-prop-needs-declared-setup";
                }
            }
            if (isScene && !legacy && state == "effective" &&
                (option == "exp2-light-none" || option == "exp2-weather-none" ||
                 (field.axis == "beachProps" && p.choices.empty()))) {
                state = "neutral";
                rule = "no-explicit-environment-override";
            }
            if (p.valid && isScene && !legacy && state == "effective") {
                const bool coastalField = field.axis == "coastalWeather" || field.axis == "beachProps";
                const bool poolOption = option == "exp2-pool-eye-level" || option == "exp2-light-pool-reflect";
                const auto variant = std::ranges::find_if(studio251::SceneVariants, [&](const auto& row) {
                    return row.field == field.axis && row.option == option;
                });
                const auto appliesOr = [&](bool applies, std::string_view cause) {
                    if (applies) return;
                    state = "inapplicable";
                    rule = cause;
                };
                if (background.empty() && (coastalField || poolOption || field.axis == "sceneAccentColor" ||
                    field.axis == "sceneLighting")) {
                    state = "unknown";
                    rule = "background-unresolved";
                } else if (coastalField) {
                    appliesOr(std::ranges::find(studio251::CoastalBackgrounds, background) !=
                        studio251::CoastalBackgrounds.end(), "non-coastal-background");
                } else if (poolOption) {
                    appliesOr(std::ranges::find(studio251::PoolBackgrounds, background) !=
                        studio251::PoolBackgrounds.end(), "pool-background-required");
                } else if (field.axis == "sceneLighting" && activeIds.empty()) {
                    appliesOr(background != "transparent" && background != "white" && background != "tint", "empty-plain-background");
                } else if (field.axis == "sceneAccentColor") {
                    const auto palette = choiceOrDefault(scene, "palette");
                    if (palette.empty() && background != "tint") {
                        state = "unknown";
                        rule = "palette-unresolved";
                    } else appliesOr(background == "tint" || palette == "mono", "scene-accent-unused");
                }
                if (state == "effective" && variant != std::end(studio251::SceneVariants)) {
                    const auto participants = subjects(field.axis, variant->environment);
                    if (!participants) appliesOr(false, "scene-target-inactive-or-unresolved");
                    else if (participants->empty()) {
                        appliesOr(variant->environment, "scene-option-needs-participants");
                        if (state == "effective") destination["contextMode"][field.axis] = "environment";
                    } else {
                        if (option == "exp2-seated-editorial") {
                            for (const auto& actor : *participants) {
                                const auto& pose = poses.at(actor.get_ref<const std::string&>());
                                if (!pose.known) {
                                    state = "unknown";
                                    rule = "camera-target-pose-unresolved";
                                } else if (!pose.variant.seated) {
                                    appliesOr(false, "camera-needs-seated-poses");
                                    break;
                                }
                            }
                        }
                        const bool closeCrop = std::ranges::find(studio251::CloseCropCameras, option) !=
                            studio251::CloseCropCameras.end();
                        if (state == "effective" && field.axis == "camera" && closeCrop &&
                            choiceOrDefault(scene, "format") == "mascot") {
                            const auto framed = subjects("format", false);
                            appliesOr(!framed || std::ranges::none_of(*participants, [&](const J& actor) {
                                return Has(*framed, actor);
                            }), "camera-crops-mascot-target");
                        }
                        if (state == "effective") destination["contextMode"][field.axis] = "participants";
                    }
                }
            }
            if (state == "effective") Put(destination, field.field, field.value);
            emit(id, field, p.axis, state, state == "effective" ? field.value : J{}, canonical,
                 Locked(owner, field.field), rule, proof);
        }
        if (!isScene) {
            if (!legacy) {
                const auto& pose = poses.at(std::string(id)).variant;
                if (!pose.support.empty()) {
                    const bool supported = std::ranges::any_of(studio251::PoseSupports, [&](const auto& contact) {
                        return contact.id == pose.support && contact.background == background;
                    });
                    destination["actorContext"]["poseContact"] = {{"id", pose.support},
                        {"state", background.empty() ? "unknown" : supported ? "effective" : "inapplicable"}};
                    if (!supported) Diagnostic(result, "pose-contact-background", id, "pose.contact",
                        background.empty() ? "unknown" : "inapplicable");
                }
            }
            if (!legacy) for (const auto field : BodyFields) {
                const auto& value = Get(Get(destination, "attributes"), field);
                const auto* axis = Axis(field);
                const auto option = axis ? Choice(*axis, value) : std::nullopt;
                if (!option) continue;
                const auto& node = graph_.At(*option);
                auto fragment = graph_.ids.find(node.id + "/k:sceneText");
                if (fragment == graph_.ids.end()) fragment = graph_.ids.find(node.id + "/k:en");
                if (fragment != graph_.ids.end() && !graph_.At(fragment->second).value.empty())
                    destination["bodyMorphology"].push_back({{"field", field}, {"canonicalValue", node.id},
                        {"text", graph_.At(fragment->second).value}});
            }
            const auto profiles = session.Profiles();
            for (const auto& garment : profiles.garments)
                destination["profiles"].push_back({{"slot", graph_.At(garment.slot).id}, {"piece", graph_.At(garment.piece).id},
                    {"profile", graph_.At(garment.profile).id}, {"declaration", graph_.At(garment.declaration).id}});
            if (profiles.legacy) destination["legacyProfile"] = graph_.At(*profiles.legacy).id;
        }
    };

    using Claim = std::pair<std::string, std::string>;
    std::map<std::pair<std::string, std::string>, std::vector<Claim>> claims;
    const auto claim = [&](std::string owner, const J& resources, Claim entry) {
        for (const auto& resource : resources) claims[{owner, resource.get<std::string>()}].push_back(entry);
    };
    const auto conditions = [&](const J& requirements, std::string_view owner, std::string_view field) {
        bool known = true, matches = true;
        for (const auto& r : requirements.items()) {
            const auto& value = Get(Get(effectiveCharacters.at(std::string(owner)), "attributes"), r.key());
            if (value.is_null()) known = false;
            else if (!Has(r.value(), value)) matches = false;
        }
        if (!matches || !known)
            Diagnostic(result, field, owner, "requirements", matches ? "unknown" : "conflict");
        return known && matches;
    };
    for (const auto& key : activeIds) {
        const auto id = key.get<std::string>();
        const auto& charDraft = characters.at(id);
        J& out = effectiveCharacters[id] = J::object();
        if (charDraft.contains("alias")) out["alias"] = charDraft.at("alias");
        if (charDraft.contains("references")) out["references"] = charDraft.at("references");
        evaluatedFields(charDraft, id, out, false);
        const auto& action = Get(charDraft, "action");
        const auto actionId = Str(action, "actionId"), secondId = Str(action, "action2Id");
        if (actionId.empty()) {
            if (!secondId.empty()) Diagnostic(result, "complement-without-action", id, "action.action2Id", "inapplicable");
            continue;
        }
        const auto& definition = FindId(rules_.at("actions"), actionId);
        if (definition.is_null()) {
            Diagnostic(result, "unknown-action", id, "action.actionId", "unknown");
            continue;
        }
        if (Str(definition, "coverage") == "unknown") {
            Diagnostic(result, "action-coverage-unknown", id, "action.actionId", "unknown");
            continue;
        }
        if (!conditions(Get(definition, "requires", EmptyObject), id, "action-requirements")) continue;
        out["action"] = {{"actionId", actionId}};
        claim(id, Get(definition, "resources", EmptyArray), {"action", id});
        if (!secondId.empty()) {
            if (Has(Get(definition, "allowedAction2Ids", EmptyArray), secondId))
                out["action"]["action2Id"] = secondId;
            else Diagnostic(result, "complement-outside-domain", id, "action.action2Id", "inapplicable");
        }
    }

    for (const auto& row : draft.at("interactions")) {
        const auto id = Str(row, "id"), src = Str(row, "sourceId"), dst = Str(row, "targetId"), type = Str(row, "typeId");
        if (!characters.contains(src) || !characters.contains(dst)) {
            Diagnostic(result, "missing-interaction-endpoint", id, "participants", "conflict");
            continue;
        }
        if (!effectiveCharacters.contains(src) || !effectiveCharacters.contains(dst)) {
            Diagnostic(result, "inactive-interaction-endpoint", id, "participants", "inapplicable");
            continue;
        }
        const auto& definition = FindId(rules_.at("interactionTypes"), type);
        if (definition.is_null() || Str(definition, "coverage") == "unknown") {
            Diagnostic(result, "interaction-coverage-unknown", id, "typeId", "unknown");
            continue;
        }
        if (!conditions(Get(definition, "requiresSource", EmptyObject), src, id) ||
            !conditions(Get(definition, "requiresTarget", EmptyObject), dst, id)) continue;
        auto& out = effectiveRelations[id] = {{"id", id}, {"sourceId", src}, {"targetId", dst}, {"typeId", type}};
        claim(src, Get(definition, "sourceResources", EmptyArray), {"interaction", id});
        claim(dst, Get(definition, "targetResources", EmptyArray), {"interaction", id});
        if (const auto& response = Get(row, "response"); !response.is_null()) {
            const auto second = Str(response, "typeId");
            if (Has(Get(definition, "allowedResponseIds", EmptyArray), second)) {
                const auto& definition = FindId(rules_.at("responseTypes"), second);
                if (conditions(Get(definition, "requires", EmptyObject), dst, id + ".response")) {
                    out["response"] = response;
                    claim(dst, Get(definition, "resources", EmptyArray), {"response", id});
                }
            } else Diagnostic(result, "response-outside-domain", id, "response", "inapplicable");
        }
    }
    for (const auto& [resource, requested] : claims) if (requested.size() > 1) {
        for (const auto& [kind, id] : requested) {
            Diagnostic(result, "resource-conflict:" + resource.first + ":" + resource.second, id, kind, "conflict");
            if (kind == "action") effectiveCharacters[id].erase("action");
            else if (kind == "interaction") effectiveRelations.erase(id);
            else if (effectiveRelations.contains(id)) effectiveRelations[id].erase("response");
        }
    }
    const auto project = [&](std::string_view owner, std::string_view field, std::string_view axisName,
                             const J& selected, const J& applied, bool locked) {
        if (selected.is_null()) return;
        const auto* axis = Axis(axisName);
        J canonical = J::array();
        if (axis) if (const auto value = Choice(*axis, selected)) canonical.push_back(graph_.At(*value).id);
        auto status = applied.is_null() ? "inapplicable"sv : "effective"sv;
        if (applied.is_null()) for (const auto& diagnostic : result.at("diagnostics")) {
            if (Str(diagnostic, "owner") != owner) continue;
            if (Str(diagnostic, "state") == "conflict") { status = "conflict"; break; }
            if (Str(diagnostic, "state") == "unknown") status = "unknown";
        }
        emit(owner, {std::string(field), {}, {}, selected}, axis, status,
             applied, canonical, locked, "declarative-scene-rule");
    };
    for (const auto& key : activeIds) {
        const auto id = key.get<std::string>();
        const auto& owner = characters.at(id);
        const auto& out = Get(effectiveCharacters.at(id), "action");
        for (const auto& [name, axis] : {std::pair{"actionId", "action"}, std::pair{"action2Id", "action2"}}) {
            const auto path = "action."s + name;
            project(id, path, axis, Get(Get(owner, "action"), name), Get(out, name), Locked(owner, path));
        }
    }
    for (const auto& row : draft.at("interactions")) {
        const auto id = Str(row, "id");
        const auto& out = Get(effectiveRelations, id);
        project(id, "typeId", "interaction", row.at("typeId"), Get(out, "typeId"), false);
        project(id, "response.typeId", "response", Get(Get(row, "response"), "typeId"),
                Get(Get(out, "response"), "typeId"), false);
    }
    evaluatedFields(scene, SceneOwner, effectiveScene, true);
    if (!legacy && choiceOrDefault(scene, "format") == "mascot") {
        if (const auto framed = subjects("format", false)) for (const auto& id : *framed) {
            const auto& key = id.get_ref<const std::string&>();
            const auto edge = poses.at(key).variant.edge;
            if (!edge.empty()) effectiveCharacters.at(key)["actorContext"]["mascotEdge"] = edge;
        }
    }
    effectiveScene["targets"] = J::object();
    for (const auto& row : Get(scene, "targets", EmptyObject).items()) {
        const auto kind = Str(row.value(), "kind"), id = Str(row.value(), "id");
        if (kind == "scene" || (kind == "character" && effectiveCharacters.contains(id)) ||
            (kind == "interaction" && effectiveRelations.contains(id))) effectiveScene["targets"][row.key()] = row.value();
        else Diagnostic(result, "inactive-or-missing-target", SceneOwner, row.key(), "inapplicable");
    }
    result["counts"]["effectiveRelations"] = effectiveRelations.size();
    result["counts"]["instantiatedSelections"] = result.at("fields").size();
    result["ruleCoverage"] = {{"templatesAndSubstitution", "outside-model"}, {"legacyShape", "preserved"},
        {"contextualApplicability", "Studio Core 03efc50"},
        {"unknown", std::ranges::count_if(result.at("diagnostics"), [](const J& row) { return row.at("state") == "unknown"; })}};
    return result;
}

J SceneModel::Migrate(const J& selection, std::string_view characterId, std::string_view sourceCatalogRef) const {
    Require(selection.is_object() && IsId(characterId), "Expected a legacy selection and a stable character ID");
    const auto id = std::string(characterId);
    J draft = {{"schemaVersion", Version}, {"catalogRef", catalogRef_}, {"scene", J::object()},
        {"characters", {{id, J::object()}}}, {"activeCharacterIds", J::array({id})}, {"interactions", J::array()},
        {"legacy", {{"source", selection}, {"compatibility", true}, {"sourceCatalogRef", sourceCatalogRef}}}};
    auto& actor = draft["characters"][id];
    auto& scene = draft["scene"];
    const auto& payload = Get(selection, "selection", selection);
    Require(payload.is_object(), "Invalid legacy selection wrapper");
    const auto& layout = Get(payload, "values", EmptyObject);
    Require(layout.is_object(), "Invalid legacy values");
    for (const auto& row : layout.items()) {
        if (row.key() == "outfit") {
            const auto value = row.value().get<std::string>();
            scene["legacyOutfitAlias"] = value;
            if (value == "build" || value == "builddress") actor["outfit"]["mode"] = value == "build" ? "pieces" : "dress";
            else {
                actor["outfit"]["mode"] = "ready";
                actor["outfit"]["slots"]["full"]["pieceId"] = value == "styled" ? "@theme" : value;
            }
            continue;
        }
        if (Str(rules_.at("fieldScopes"), row.key()) == "scene") Put(scene, FieldPath(row.key()), row.value());
        else if (row.key().starts_with("outfit.") || rules_.at("fieldScopes").contains(row.key()))
            Put(actor, FieldPath(row.key()), row.value());
    }
    if (payload.contains("prefabId")) actor["pose"]["prefabId"] = payload.at("prefabId");
    if (selection.contains("references")) actor["references"] = selection.at("references");
    else if (selection.contains("reference")) actor["references"] = J::array({selection.at("reference")});
    for (const auto& row : Get(payload, "custom", EmptyObject).items()) {
        const auto global = Str(rules_.at("fieldScopes"), row.key()) == "scene";
        (global ? scene : actor)["custom"][row.key()] = row.value();
    }
    const auto& locks = Get(selection, "locks", EmptyArray);
    CheckStrings(locks, "Invalid legacy lock list");
    for (const auto& raw : locks) {
        const auto field = raw.get<std::string>();
        const auto axis = field.starts_with("attributes.") ? field.substr(11) : field;
        (Str(rules_.at("fieldScopes"), axis) == "scene" ? scene : actor)["locks"].push_back(field);
    }
    if (const auto& color = Get(layout, "accentColor"); color.is_string()) scene["attributes"]["sceneAccentColor"] = color;
    else if (const auto axis = Axis("accentColor"); axis) {
        const auto fallback = graph_.ids.find(graph_.At(axis->axis).id + "/k:default");
        if (fallback != graph_.ids.end()) scene["attributes"]["sceneAccentColor"] = graph_.At(fallback->second).value;
    }
    for (const auto field : {"camera", "focus"}) if (layout.contains(field))
        scene["targets"][field] = {{"kind", "character"}, {"id", id}};
    Validate(draft);
    return draft;
}

std::string SceneModel::ResolveCharacter(const J& draft, std::string_view input) const {
    const auto& characters = draft.at("characters");
    if (characters.contains(std::string(input))) return std::string(input);
    const auto alias = FoldAlias(input);
    Require(!alias.empty(), "Missing character selection");
    std::string match;
    for (const auto& row : characters.items()) if (FoldAlias(Str(row.value(), "alias")) == alias) {
        Require(match.empty(), "Ambiguous character alias");
        match = row.key();
    }
    Require(!match.empty(), "Unknown character");
    return match;
}

J SceneModel::NewCharacter(J& draft, std::string_view id, std::string_view alias) const {
    Validate(draft);
    auto& characters = draft.at("characters");
    const auto key = std::string(id);
    Require(IsId(id) && !characters.contains(key) && characters.size() < budget_.characters,
            "Choose a unique character ID within the budget");
    characters[key] = {{"alias", alias}, {"attributes", J::object()}, {"locks", J::array()}};
    if (draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
    return characters.at(key);
}

J SceneModel::RemoveCharacter(J& draft, std::string_view id) const {
    Validate(draft);
    const auto key = std::string(id);
    Require(draft.at("characters").contains(key), "Unknown character ID");
    auto& active = draft.at("activeCharacterIds");
    if (const auto found = std::ranges::find(active, J(key)); found != active.end()) active.erase(found);
    draft.at("characters").erase(key);
    if (draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
    J report = J::array();
    for (const auto& row : draft.at("interactions"))
        if (Str(row, "sourceId") == id || Str(row, "targetId") == id) report.push_back(row.at("id"));
    return report;
}

J SceneModel::CopyTraits(J& draft, std::string_view sourceId, std::string_view targetId,
                         const std::vector<std::string>& fields) const {
    Validate(draft);
    auto& characters = draft.at("characters");
    const auto& source = characters.at(std::string(sourceId));
    auto& target = characters.at(std::string(targetId));
    const auto supported = Selections(source, false);
    J report = {{"copied", J::array()}, {"locked", J::array()}, {"unavailable", J::array()}, {"diagnostics", J::array()}};
    std::set<std::string> visited;
    for (const auto& input : fields) {
        const auto field = FieldPath(input);
        if (!visited.insert(field).second) continue;
        const auto name = field.starts_with("attributes.") ? std::string_view(field).substr(11) : ""sv;
        const auto sceneOnlyBody = IsBody(name) && SceneOnly(name);
        const auto present = std::ranges::find(supported, field, &SelectionField::field) != supported.end();
        if (!present && !sceneOnlyBody) report["unavailable"].push_back(field);
        else if (Locked(target, field)) report["locked"].push_back(field);
        else {
            auto value = present ? PathValue(source, field) : J(DefaultChoice(name));
            if (sceneOnlyBody) {
                const auto id = SourceChoice(name, value);
                if (id.empty()) {
                    report["unavailable"].push_back(field);
                    continue;
                }
                value = id;
            }
            Put(target, field, std::move(value));
            report["copied"].push_back(field);
        }
    }
    if (!report["copied"].empty() && draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
    const auto evaluation = Evaluate(draft);
    for (const auto& row : evaluation.at("fields")) if (Str(row, "owner") == targetId &&
        row.at("state") != "effective" && row.at("state") != "neutral" && Has(report.at("copied"), row.at("field"))) report["diagnostics"].push_back(row);
    return report;
}

void SceneModel::ChangeAction(J& draft, std::string_view id, const J& actionId) const {
    Validate(draft);
    auto& owner = draft.at("characters").at(std::string(id));
    Require(!Locked(owner, "action.actionId") && !Locked(owner, "action.action2Id"), "Action or complement is locked");
    Require(actionId.is_null() || (actionId.is_string() &&
            !FindId(rules_.at("actions"), actionId.get<std::string>()).is_null()), "Unknown action");
    auto& action = owner["action"];
    const auto previous = Str(action, "actionId"), complement = Str(action, "action2Id");
    if (Get(action, "actionId") == actionId) return;
    if (!previous.empty() && !complement.empty()) action["retainedAction2"][previous] = complement;
    action["actionId"] = actionId;
    action["action2Id"] = !actionId.is_null() ? Get(Get(action, "retainedAction2"), actionId.get<std::string>()) : J{};
    if (draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
}

void SceneModel::ChangeInteractionType(J& draft, std::string_view id, std::string_view typeId) const {
    Validate(draft);
    Require(!FindId(rules_.at("interactionTypes"), typeId).is_null(), "Unknown interaction type");
    auto& all = draft.at("interactions");
    const auto found = std::ranges::find_if(all, [&](const J& row) { return Str(row, "id") == id; });
    Require(found != all.end(), "Unknown interaction ID");
    if (Str(*found, "typeId") == typeId) return;
    if (found->contains("response")) (*found)["retainedResponses"][Str(*found, "typeId")] = found->at("response");
    (*found)["typeId"] = typeId;
    const auto retained = Get(Get(*found, "retainedResponses"), typeId);
    if (!retained.is_null()) (*found)["response"] = retained;
    else found->erase("response");
    if (draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
}

J SceneModel::ApplyPreset(const J& draft, std::string_view presetId, const std::map<std::string, std::string>& roleIds,
                          std::string_view instanceId) const {
    Validate(draft);
    const auto& prototype = FindId(rules_.at("scenePresets"), presetId);
    Require(!prototype.is_null() && IsId(instanceId), "Unknown preset or invalid application ID");
    J output = draft;
    auto& characters = output.at("characters");
    Require(roleIds.size() == prototype.at("characters").size(), "An ID is required for every preset role");
    for (const auto& role : prototype.at("characters").items()) {
        const auto& id = roleIds.at(role.key());
        Require(IsId(id) && !characters.contains(id), "Preset role IDs must be new and distinct");
        characters[id] = role.value();
    }
    auto& active = output.at("activeCharacterIds");
    for (const auto& role : prototype.at("activeCharacterIds")) active.push_back(roleIds.at(role.get<std::string>()));
    auto& interactions = output.at("interactions");
    for (auto row : prototype.at("interactions")) {
        row["id"] = std::string(instanceId) + ":" + Str(row, "id");
        for (const auto key : {"sourceId", "targetId"}) row[key] = roleIds.at(Str(row, key));
        interactions.push_back(std::move(row));
    }
    auto& scene = output.at("scene");
    for (const auto& row : Get(Get(prototype, "scene"), "attributes", EmptyObject).items()) {
        const auto field = "attributes." + row.key();
        if (!Locked(scene, field) && PathValue(scene, field).is_null()) Put(scene, field, row.value());
    }
    if (output.contains("legacy")) output["legacy"]["compatibility"] = false;
    Validate(output);
    return output;
}

J SceneModel::Search(const J& draft, std::string_view owner, const J& query, std::stop_token stop) const {
    using namespace std::chrono;
    if (CanRebase(draft)) return Search(Rebase(draft), owner, query, stop);
    Validate(draft);
    const auto isScene = owner == SceneOwner;
    const auto key = std::string(owner);
    const auto& selected = isScene ? draft.at("scene") : draft.at("characters").at(key);
    const auto& requested = query.at("scopes");
    const auto& contains = Get(query, "contains", EmptyObject);
    Require(requested.is_array() && !requested.empty() && requested.size() <= 128 && contains.is_object(),
            "Expected 1 to 128 scoped query rows and an optional containment map");
    if (stop.stop_requested() || Get(query, "cancel") == true)
        return {{"status", "UNKNOWN"}, {"stop", "Cancelled"}, {"countExact", false}, {"owner", owner}};
    if (draft.at("catalogRef") != catalogRef_)
        return {{"status", "UNKNOWN"}, {"stop", "Catalog revision mismatch"}, {"countExact", false}, {"owner", owner}};
    if (!isScene && !Has(draft.at("activeCharacterIds"), key)) {
        const auto possible = contains.empty();
        return {{"status", possible ? "SAT" : "UNSAT"}, {"countExact", true}, {"stop", "Inactive character"},
                {"rawCount", possible ? "1" : "0"}, {"effectiveCount", possible ? "1" : "0"}, {"owner", owner}};
    }

    const auto began = steady_clock::now();
    SearchQuery search;
    search.maxStates = std::min(query.value("maxStates", search.maxStates), std::size_t{10'000'000});
    search.maxResults = std::min(query.value("maxResults", search.maxResults), std::size_t{50'000});
    search.maxTime = milliseconds(std::clamp(query.value("milliseconds", 3000), 0, 60000));
    search.seed = query.value("seed", std::uint64_t{0});
    const auto method = query.value("mode", "find"s);
    if (method == "find") search.mode = SearchMode::Find;
    else if (method == "enumerate") search.mode = SearchMode::Enumerate;
    else if (method == "count") search.mode = SearchMode::Count;
    else if (method == "sample") search.mode = SearchMode::Sample;
    else Require(false, "Unsupported search mode");
    const auto axisPath = [&](std::string_view field) -> std::pair<const Dimension*, ConstraintScope> {
        const Dimension* axis = nullptr;
        const Dimension* slot = nullptr;
        if (field.starts_with("attributes.")) {
            field.remove_prefix(11);
            Require(Str(rules_.at("fieldScopes"), field) == (isScene ? "scene" : "character"), "Query field belongs to another owner");
            axis = Axis(field);
        } else if (!isScene) {
            if (field == "outfit.mode") axis = Axis(field);
            else if (field == "action.actionId") axis = Axis("action");
            else if (field == "action.action2Id") axis = Axis("action2");
            else if (field.starts_with("outfit.slots.")) {
                const auto tail = field.substr(13);
                const auto dot = tail.find('.');
                const auto choice = dot == std::string_view::npos ? ""sv : tail.substr(dot + 1);
                slot = Axis("outfits.slot." + std::string(tail.substr(0, dot)));
                if (choice == "pieceId") { axis = slot; slot = nullptr; }
                else if (slot && choice.starts_with("properties."))
                    axis = Axis("outfits.property." + std::string(choice.substr(11)));
            }
        }
        Require(axis != nullptr, "Unknown query scope or prefab application");
        return {axis, {axis->axis, slot ? slot->axis : NoConstraintVertex}};
    };
    std::map<std::string, const J*, std::less<>> paths;
    for (const auto& row : requested)
        Require(row.is_object() && !Str(row, "field").empty() && paths.emplace(Str(row, "field"), &row).second,
                "Query scope must be named and unique");
    for (const auto& row : contains.items()) if (!paths.contains(row.key())) paths.emplace(row.key(), nullptr);

    const auto hasPath = [&](std::string_view field) { return paths.contains(field); };
    const auto unsupported = [&](std::string_view reason) {
        return J{{"status", "UNKNOWN"}, {"owner", owner}, {"stop", reason}, {"countExact", false}};
    };
    if ((hasPath("action.actionId") && hasPath("action.action2Id")) ||
        (hasPath("attributes.species") && (hasPath("attributes.ears") || hasPath("attributes.tail"))))
        return unsupported("Joint contextual query is outside this CSP projection");

    bool unresolved = false, unresolvedFixedContext = false;
    std::map<std::string, J, std::less<>> predicates;
    const auto require = [&](const J& definition, std::string_view field) {
        for (const auto& row : Get(definition, field, EmptyObject).items()) {
            const auto name = "attributes." + row.key();
            if (!predicates.contains(name)) predicates[name] = row.value();
            else std::erase_if(predicates[name].get_ref<J::array_t&>(), [&](const J& value) { return !Has(row.value(), value); });
        }
    };
    if (!isScene) {
        const auto action = Str(Get(selected, "action"), "actionId");
        const auto& actionDef = FindId(rules_.at("actions"), action);
        if (!hasPath("action.actionId") && !action.empty()) {
            if (actionDef.is_null() || Str(actionDef, "coverage") == "unknown") unresolvedFixedContext = true;
            else require(actionDef, "requires");
        }
        for (const auto& row : draft.at("interactions")) {
            const auto src = Str(row, "sourceId"), dst = Str(row, "targetId");
            if ((src != key && dst != key) || !Has(draft.at("activeCharacterIds"), src) ||
                !Has(draft.at("activeCharacterIds"), dst)) continue;
            const auto& definition = FindId(rules_.at("interactionTypes"), Str(row, "typeId"));
            if (definition.is_null() || Str(definition, "coverage") == "unknown") unresolvedFixedContext = true;
            else {
                require(definition, src == key ? "requiresSource" : "requiresTarget");
                const auto other = src == key ? dst : src;
                for (const auto& r : Get(definition, src == key ? "requiresTarget" : "requiresSource", EmptyObject).items()) {
                    const auto value = PathValue(draft.at("characters").at(other), "attributes." + r.key());
                    if (value.is_null() || !Has(r.value(), value)) unresolvedFixedContext = true;
                }
                if (dst == key) {
                    const auto& response = FindId(rules_.at("responseTypes"), Str(Get(row, "response"), "typeId"));
                    require(response, "requires");
                }
            }
        }
    }
    for (const auto& [field, values] : predicates)
        if (!paths.contains(field) && !Has(values, PathValue(selected, field))) unresolvedFixedContext = true;

    const auto flags = Evaluate(draft);
    for (const auto& diag : flags.at("diagnostics"))
        if (Str(diag, "code").starts_with("resource-conflict:") && !hasPath("action.actionId")) unresolvedFixedContext = true;
    // Scene guards can read another value in the same query. Validate complete
    // candidates through the same scoped evaluator, with all assignments applied.
    struct ContextScope { std::string field; ConstraintScope scope; bool multiple; };
    std::vector<ContextScope> contextScopes;
    const bool needsContext = isScene || hasPath("attributes.gaze") || hasPath("attributes.expression") ||
        hasPath("attributes.streamProp");
    for (const auto& [field, options] : paths) {
        const auto [axis, scope] = axisPath(field);
        if (needsContext) contextScopes.push_back({field, scope, axis->multiple});
        std::vector<Vertex> pool;
        if (options && options->contains("values")) {
            Require(options->at("values").is_array(), "Expected a value pool");
            for (const auto& item : options->at("values")) {
                const auto resolved = Choice(*axis, item);
                Require(resolved.has_value(), "Query value is outside its canonical axis");
                pool.push_back(*resolved);
            }
        } else pool = axis->choices;
        const auto keyOf = [&](Vertex vertex) {
            const auto& value = graph_.At(vertex);
            return value.sourceId.empty() ? value.value : value.sourceId;
        };
        if (const auto rule = predicates.find(field); rule != predicates.end())
            std::erase_if(pool, [&](Vertex v) { return !Has(rule->second, keyOf(v)); });
        const auto contextDependent = field.starts_with("action.") || field == "attributes.ears" || field == "attributes.tail";
        if (contextDependent) {
            std::erase_if(pool, [&](Vertex v) {
                if (stop.stop_requested() || steady_clock::now() - began >= search.maxTime) return true;
                auto proposal = draft;
                auto& target = isScene ? proposal.at("scene") : proposal.at("characters").at(key);
                const auto id = keyOf(v);
                Put(target, field, axis->multiple ? J::array({id}) : J(id));
                const auto result = Evaluate(proposal);
                const auto& fields = result.at("fields");
                const auto found = std::ranges::find_if(fields, [&](const J& row) {
                    return Str(row, "owner") == owner && Str(row, "field") == field;
                });
                if (found != fields.end() && Str(*found, "state") == "effective") return false;
                if (found != fields.end() && Str(*found, "state") == "unknown") unresolved = true;
                if (field.starts_with("action.") && (std::ranges::any_of(result.at("diagnostics"), [&](const J& row) {
                    return Str(row, "owner") == owner && row.at("state") == "unknown";
                }))) unresolved = true;
                return true;
            });
        }
        const auto append = [&](const J& choice, std::vector<ScopedValue>& into) {
            const auto values = choice.is_array() ? choice : J::array({choice});
            for (const auto& value : values) {
                const auto vertex = Choice(*axis, value);
                if (vertex) into.push_back({scope, *vertex});
                else unresolved = true;
            }
        };
        auto selectedValue = PathValue(selected, field);
        const auto name = field.starts_with("attributes.") ? std::string_view(field).substr(11) : ""sv;
        const auto neutral = IsBody(name) ? Choice(*axis, J(NotSet)) :
            field == "attributes.sceneLighting" ? Choice(*axis, J("exp2-light-none")) :
            field == "attributes.coastalWeather" ? Choice(*axis, J("exp2-weather-none")) : std::optional<Vertex>{};
        if (neutral) {
            search.neutral.push_back({scope, *neutral});
            if (selectedValue.is_null() && IsBody(name)) selectedValue = NotSet;
        }
        if (!selectedValue.is_null() && Locked(selected, field)) append(selectedValue, search.locks);
        if (contains.contains(field)) append(contains.at(field), search.contains);
        search.scopes.push_back({scope, std::move(pool)});
    }
    if (needsContext) search.checkContext = [&](const std::vector<ScopedValue>& values) {
        auto proposal = draft;
        auto& target = isScene ? proposal.at("scene") : proposal.at("characters").at(key);
        for (const auto& row : contextScopes) {
            J assigned = row.multiple ? J::array() : J{};
            for (const auto& choice : values) {
                if (choice.scope != row.scope) continue;
                const auto& node = graph_.At(choice.value);
                const auto& id = node.sourceId.empty() ? node.value : node.sourceId;
                if (row.multiple) assigned.push_back(id);
                else assigned = id;
            }
            if (assigned.is_null()) continue;
            Put(target, row.field, std::move(assigned));
        }
        const auto projected = Evaluate(proposal);
        bool unknown = false;
        for (const auto& record : projected.at("fields")) {
            const auto field = Str(record, "field");
            if (Str(record, "owner") != owner || !paths.contains(field)) continue;
            const auto state = Str(record, "state");
            if (state == "conflict" || state == "inapplicable") return OptionState::Blocked;
            unknown |= state == "unknown";
        }
        return unknown ? OptionState::Unknown : OptionState::Available;
    };
    // Keep the wardrobe inputs fixed when queried. Other independent stored
    // fields stay in the draft outside this subspace.
    const auto wardrobeQuery = std::ranges::any_of(paths, [](const auto& row) { return row.first.starts_with("outfit."); });
    for (const auto& field : Selections(selected, isScene)) {
        if (!wardrobeQuery || hasPath(field.field) ||
            (!field.field.starts_with("outfit.") && field.field != "attributes.theme")) continue;
        if (const auto* axis = Axis(field.axis)) {
            const auto* slot = field.slot.empty() ? nullptr : Axis("outfits.slot." + field.slot);
            const auto values = field.value.is_array() ? field.value : J::array({field.value});
            for (const auto& value : values) {
                if (const auto v = Choice(*axis, value)) search.locks.push_back({{axis->axis, slot ? slot->axis : NoConstraintVertex}, *v});
                else unresolved = true;
            }
        }
    }
    if (stop.stop_requested()) return unsupported("Cancelled");
    const auto spent = duration_cast<milliseconds>(steady_clock::now() - began);
    if (spent >= search.maxTime) return unsupported("Time limit");
    search.maxTime -= spent;
    ConfigurationSearch worker(graph_, std::move(search));
    while (worker.Report().stop == SearchStop::Running) {
        if (stop.stop_requested()) worker.Cancel();
        else worker.Advance(milliseconds(3));
    }
    const auto& report = worker.Report();
    const auto status = unresolvedFixedContext || (unresolved && report.status != SearchStatus::Sat)
        ? SearchStatus::Unknown : report.status;
    J witnesses = J::array();
    for (const auto& witness : report.witnesses) {
        J rows = J::array();
        for (const auto& row : witness.raw) {
            rows.push_back({{"owner", owner}, {"axis", graph_.At(row.choice.scope.axis).id},
                {"slot", row.choice.scope.slot == NoConstraintVertex ? J{} : J(graph_.At(row.choice.scope.slot).id)},
                {"value", graph_.At(row.choice.value).id}, {"locked", row.locked},
                {"effective", row.use == ValueUse::Effective}, {"neutral", row.use == ValueUse::Neutral}});
        }
        witnesses.push_back(std::move(rows));
    }
    return {{"owner", owner}, {"status", SearchStatusName(status)},
        {"stop", unresolvedFixedContext ? "Unresolved fixed context"sv : SearchStopName(report.stop)},
        {"countExact", report.countExact && !unresolved && !unresolvedFixedContext}, {"rawCount", report.rawCount},
        {"effectiveCount", report.effectiveCount}, {"states", report.states}, {"pruned", report.pruned},
        {"conflicts", report.conflicts},
        {"independentCardinality", report.independentCardinality ? J(*report.independentCardinality) : J{}},
        {"unresolvedContext", unresolved || unresolvedFixedContext}, {"witnesses", std::move(witnesses)}};
}
}  // namespace explorer
