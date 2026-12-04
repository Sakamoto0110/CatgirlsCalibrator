#include "GraphEngine.hpp"
#include "Layout.hpp"
#include "Semantic.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace explorer;
using J = EngineJson;

namespace {
void Check(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }

J ReadSceneJson(const std::filesystem::path& path) { return J::parse(ReadEngineInput(path)); }

class SceneHarness {
public:
    explicit SceneHarness(const std::filesystem::path& directory) : catalog(EngineCatalog::FromScene(directory)) {}
    Graph Projection() const { return Graph::FromCatalog(catalog); }
    J Evaluate(const J& draft) const { return catalog.Scene(CGE_SCENE_EVALUATE, draft.dump()); }
    J Rebase(const J& draft) const { return catalog.Scene(CGE_SCENE_REBASE, draft.dump()); }
    J Migrate(const J& legacy, std::string_view id, std::string_view sourceCatalogRef) const {
        const J request = {{"characterId", id}, {"sourceCatalogRef", sourceCatalogRef}};
        return catalog.Scene(CGE_SCENE_MIGRATE, legacy.dump(), request.dump());
    }
    J Search(const J& draft, std::string_view owner, J request) const {
        request["owner"] = owner;
        return catalog.Scene(CGE_SCENE_QUERY, draft.dump(), request.dump());
    }
    J Edit(J& draft, std::string_view operation, J request) const {
        request["operation"] = operation;
        auto result = catalog.Scene(CGE_SCENE_EDIT, draft.dump(), request.dump());
        draft = std::move(result.at("draft"));
        return std::move(result.at("report"));
    }
    J CopyTraits(J& draft, std::string_view source, std::string_view target, const J& fields) const {
        return Edit(draft, "copyTraits", {{"sourceId", source}, {"targetId", target}, {"fields", fields}});
    }
    void ChangeAction(J& draft, std::string_view id, const J& action) const {
        Edit(draft, "action", {{"characterId", id}, {"actionId", action}});
    }
    void ChangeInteractionType(J& draft, std::string_view id, std::string_view type) const {
        Edit(draft, "interactionType", {{"interactionId", id}, {"typeId", type}});
    }

private:
    EngineCatalog catalog;
};

bool HasDiagnostic(const J& result, std::string_view code) {
    return std::ranges::any_of(result.at("diagnostics"), [&](const J& row) {
        return row.at("code").get_ref<const std::string&>() == code;
    });
}

bool Rejects(const SceneHarness& model, J input) {
    try { (void)model.Evaluate(input); return false; }
    catch (const std::exception&) { return true; }
}

void IdentityAndLayout(const Graph& stable, const Graph& expanded) {
    const auto old = Arrange(stable), now = Arrange(expanded);
    ValidateLayout(expanded, now);
    for (Vertex i = 0; i < stable.nodes.size(); ++i) {
        const auto& before = old[i];
        const auto& after = now.at(expanded.ids.at(stable.At(i).id));
        if (before.position != after.position || before.volume.low != after.volume.low ||
            before.volume.high != after.volume.high || before.radius != after.radius)
            throw std::runtime_error("Experimental scene displaced " + stable.At(i).id);
    }
    Check(expanded.ids.contains("scene25#/k:actions/id:read") &&
          expanded.ids.contains("scene25#/k:responseTypes/id:wave-back"), "New vocabularies lack canonical graph vertices");
    std::cout << "unchanged positions and volumes: " << stable.nodes.size() << '\n';
}

void CheckAppendedPrefab(const Graph& graph) {
    const auto prefab = graph.ids.find("prefabs#/k:prefabs/id:mirror-selfie-full");
    if (prefab == graph.ids.end()) return;  // Earlier scene catalogs do not have this prefab.
    const auto collection = graph.ids.at("prefabs#/k:prefabs");
    const auto vertex = prefab->second;
    Check(graph.At(vertex).parent == collection, "The reserved prefab left its canonical collection");
    const auto axis = std::ranges::find(graph.dimensions, "prefabs.selection", &Dimension::name);
    Check(axis != graph.dimensions.end() && std::ranges::find(axis->choices, vertex) != axis->choices.end(),
          "The reserved prefab is missing from the selectable prefab dimension");

    std::vector<Vertex> subtree{vertex};
    for (std::size_t i = 0; i < subtree.size(); ++i) {
        const auto& children = graph.At(subtree[i]).children;
        subtree.insert(subtree.end(), children.begin(), children.end());
    }
    Check(subtree.size() == 11, "The reserved prefab subtree is incomplete");
    SceneHierarchy hierarchy;
    hierarchy.Toggle(graph, collection);
    Check(!hierarchy.Visible(vertex) && hierarchy.Representative(vertex) == collection,
          "The reserved prefab did not follow the collection's fold");
    hierarchy.Reveal(graph, vertex);
    Check(std::ranges::all_of(subtree, [&](Vertex child) { return hierarchy.Visible(child); }),
          "Revealing the reserved prefab did not restore its visible subtree");
}

void Lifecycle(const SceneHarness& model, J draft) {
    const auto original = draft;
    const auto start = model.Evaluate(draft);
    const auto& before = start.at("effectiveScene");
    Check(before.at("characters").at("a").at("action").at("action2Id") == "turn-page", "Action2 was not resolved");
    Check(!before.at("characters").at("a").at("outfit").at("slots").contains("legs") &&
          before.at("characters").at("b").at("outfit").at("slots").at("legs").at("pieceId") == "thighhigh",
          "Wardrobe coverage leaked to another actor");
    Check(before.at("interactions").at("address").at("response").at("typeId") == "look-toward-source" &&
          !before.at("interactions").at("answer").contains("response"), "Response is not isolated by relation ID");
    draft["activeCharacterIds"] = J::array();
    const auto zero = model.Evaluate(draft);
    Check(zero.at("effectiveScene").at("characters").empty() && zero.at("effectiveScene").at("interactions").empty() &&
          !zero.at("effectiveScene").at("scene").at("attributes").contains("focus"),
          "Zero mode included person data or a subject-only composition field");
    const J dormant = model.Search(draft, "a", {{"scopes", J::array({{{"field", "attributes.hairColor"}}})}});
    Check(dormant.at("effectiveCount") == "1", "Suspended states multiplied the effective count");
    draft = J::parse(draft.dump());
    draft["activeCharacterIds"] = J::array({"b", "a"});
    Check(draft.at("characters") == original.at("characters") &&
          model.Evaluate(draft).at("effectiveScene").at("interactions") == before.at("interactions"),
          "Reactivation or reordering changed IDs, locks, references or relations");
    draft["activeCharacterIds"].push_back("c");
    Check(model.Evaluate(draft).at("effectiveScene").at("characters").size() == 3, "Core imposed the Studio UI's capacity limit");
    draft["characters"]["b"]["alias"] = "Avery";
    bool ambiguous = false;
    try { model.Edit(draft, "rename", {{"characterId", " avery "}, {"alias", "Ambiguous"}}); }
    catch (const std::invalid_argument&) { ambiguous = true; }
    Check(ambiguous, "Alias ambiguity was resolved silently");
    model.Edit(draft, "rename", {{"characterId", "b"}, {"alias", "{{hairColor}}"}});
    Check(model.Evaluate(draft).at("effectiveScene").at("characters").at("b").at("alias") == "{{hairColor}}",
          "Alias was expanded as code");
    const auto report = model.CopyTraits(draft, "a", "b", {"attributes.hairColor", "attributes.species"});
    draft["characters"]["a"]["attributes"]["hairColor"] = "platinum";
    Check(report.at("copied") == J::array({"attributes.hairColor"}) && report.at("locked") == J::array({"attributes.species"}) &&
          draft.at("characters").at("b").at("attributes").at("hairColor") == "honey", "Selective copy was not a snapshot");
    model.Edit(draft, "createCharacter", {{"id", "d"}, {"alias", "New"}});
    Check(draft.at("characters").at("d").at("attributes").empty(), "A new character copied an existing one");
    const auto lost = model.Edit(draft, "removeCharacter", {{"id", "b"}});
    Check(lost.size() == 2 && HasDiagnostic(model.Evaluate(draft), "missing-interaction-endpoint"), "Deletion was confused with suspension");
    auto bad = original;
    bad["activeCharacterIds"].push_back("a");
    Check(Rejects(model, bad), "Duplicate active ID was accepted");
    bad = original;
    bad["interactions"][0]["targetId"] = "a";
    Check(Rejects(model, bad), "Self interaction was accepted");
    bad = original;
    bad["characterCount"] = 2;
    Check(Rejects(model, bad), "A second character-count authority was accepted");
}

void Rules(const SceneHarness& model, J draft) {
    const auto a = [&]() -> J& { return draft["characters"]["a"]; };
    model.ChangeAction(draft, "a", "photograph");
    Check(a().at("action").at("action2Id").is_null() &&
          a().at("action").at("retainedAction2").at("read") == "turn-page", "Complement did not suspend after action switch");
    model.ChangeAction(draft, "a", "read");
    Check(a().at("action").at("action2Id") == "turn-page", "Returning to an action lost its complement");
    model.ChangeAction(draft, "a", J{});
    a()["action"]["action2Id"] = "turn-page";
    Check(HasDiagnostic(model.Evaluate(draft), "complement-without-action"), "An orphan complement stayed active");
    model.ChangeAction(draft, "a", "walk");
    a()["attributes"]["idlePose"] = "behind";
    Check(HasDiagnostic(model.Evaluate(draft), "action-needs-compatible-pose"), "An incompatible walking pose did not produce a diagnostic");
    a()["attributes"]["idlePose"] = "front";
    model.ChangeAction(draft, "a", "read");
    draft["interactions"][0]["typeId"] = "wave-to";
    draft["interactions"][0]["response"]["typeId"] = "wave-back";
    Check(HasDiagnostic(model.Evaluate(draft), "resource-conflict:a:hands"), "Conflicting hand use was accepted");
    model.ChangeInteractionType(draft, "address", "talk-to");
    Check(!draft["interactions"][0].contains("response"), "Switching type retained an active response");
    model.ChangeInteractionType(draft, "address", "wave-to");
    Check(draft["interactions"][0]["response"]["typeId"] == "wave-back" &&
          !draft["interactions"][1].contains("response"), "Restored response leaked across interactions");
    draft["activeCharacterIds"] = J::array({"a"});
    const auto inactive = model.Evaluate(draft);
    Check(inactive.at("effectiveScene").at("interactions").empty() && HasDiagnostic(inactive, "inactive-interaction-endpoint"),
          "Interactions with suspended endpoints remained effective");
}

void MigrationAndSearch(const SceneHarness& model, const J& draft, const J& legacy) {
    const auto migrated = model.Migrate(legacy, "old-id", "cumulative-2.0");
    const auto loaded = J::parse(migrated.dump());
    Check(loaded.at("legacy").at("source") == legacy && model.Evaluate(loaded).at("legacyCompatibility") == true &&
          loaded.at("scene").at("attributes").at("sceneAccentColor") == "teal" &&
          loaded.at("characters").at("old-id").at("locks").size() == 2,
          "Legacy migration lost the source, scoped locks or background color");
    auto preset = draft;
    model.Edit(preset, "preset", {{"presetId", "shore-conversation"}, {"instanceId", "new"},
        {"roles", {{"speaker", "new-a"}, {"listener", "new-b"}}}});
    Check(preset.at("characters").size() == 5 &&
          preset.at("interactions").back().at("targetId") == "new-b" &&
          preset.at("interactions").back().at("id") == "new:greeting", "Preset role IDs were not remapped");
    const J q = {{"mode", "count"}, {"scopes", J::array({{{"field", "attributes.idlePose"},
        {"values", J::array({"front", "behind"})}}})}};
    auto walking = draft;
    walking["characters"]["a"]["action"] = {{"actionId", "walk"}};
    const auto a = model.Search(walking, "a", q), b = model.Search(walking, "b", q);
    Check(a.at("effectiveCount") == "1" && b.at("effectiveCount") == "2" &&
          a.at("countExact") == true && b.at("countExact") == true, "Instanced CSP did not enforce the owner-local action rule");
    auto cancelled = q;
    cancelled["cancel"] = true;
    Check(model.Search(draft, "a", cancelled).at("status") == "UNKNOWN", "Cancelled search claimed a proof");
    auto require = J{{"scopes", J::array({{{"field", "outfit.slots.legs.pieceId"}}})},
        {"contains", {{"outfit.slots.legs.pieceId", "thighhigh"}}}};
    Check(model.Search(draft, "a", require).at("status") == "UNSAT", "A raw legwear lock satisfied effective containment");
    auto unresolved = draft;
    unresolved["characters"]["a"]["action"] = {{"actionId", "future-action"}};
    Check(HasDiagnostic(model.Evaluate(unresolved), "unknown-action"), "Unmodeled action was treated as decided");
    std::cout << "owner-local exact counts: A=1; B=2; hidden containment UNSAT; cancellation UNKNOWN\n";
}
std::string FieldState(const J& result, std::string_view owner, std::string_view field) {
    for (const auto& row : result.at("fields"))
        if (row.at("owner").get_ref<const std::string&>() == owner &&
            row.at("field").get_ref<const std::string&>() == field) return row.at("state");
    throw std::runtime_error("Projected field missing: " + std::string(field));
}

void StudioRevision(const SceneHarness& model, J draft, const J& catalog, const J& legacy) {
    draft["characters"]["a"]["attributes"]["bustSize"] = "small";
    draft["characters"]["a"]["attributes"]["hipWidth"] = "wide";
    draft["characters"]["b"]["attributes"]["bustSize"] = "large";
    draft["characters"]["b"]["attributes"]["hipWidth"] = "notset";
    draft["characters"]["b"]["locks"].push_back("hipWidth");
    draft["characters"]["a"]["extensions"] = {{"retained", true}};
    draft["interactions"][0]["extensions"] = {{"retained", true}};

    const auto updated = model.Rebase(draft);
    auto expected = draft;
    expected["catalogRef"] = catalog.at("catalogRef");
    expected["scene"]["attributes"]["composition"] = "wallpaper-right";
    Check(updated == expected && draft.at("catalogRef") != catalog.at("catalogRef"),
          "Rebase changed selections, locks, relationships or extensions");
    const auto projected = model.Evaluate(draft);
    Check(projected == model.Evaluate(updated), "Evaluation did not accept the known previous revision");
    const auto& actors = projected.at("effectiveScene").at("characters");
    Check(actors.at("a").at("bodyMorphology").size() == 2 && actors.at("b").at("bodyMorphology").size() == 1 &&
          FieldState(projected, "b", "attributes.hipWidth") == "neutral", "Morphology was coupled across axes or actors");
    Check(actors.at("a").at("bodyMorphology")[0].at("canonicalValue") == "catalog#/k:vars/k:bustSize/k:options/id:small" &&
          actors.at("a").at("bodyMorphology")[1].at("canonicalValue") == "catalog#/k:vars/k:hipWidth/k:options/id:wide",
          "Morphology projection did not use the canonical option identity");

    const auto copied = model.CopyTraits(draft, "b", "a", {"hipWidth", "attributes.legProportion"});
    const auto& copiedAttributes = draft.at("characters").at("a").at("attributes");
    Check(copied.at("copied").size() == 2 && copiedAttributes.at("hipWidth") == "notset" &&
          copiedAttributes.at("legProportion") == "notset" && copiedAttributes.at("bustSize") == "small",
          "Selective copy of omitted or neutral traits changed unrelated fields");
    Check(model.CopyTraits(draft, "a", "b", {"attributes.hipWidth"}).at("locked").size() == 1,
          "Bare field lock did not prevent a morphology copy");

    auto migrated = model.Migrate(legacy, "migrated", "");
    auto& attributes = migrated["characters"]["migrated"]["attributes"];
    attributes["gluteSize"] = "medium";
    Check(model.Evaluate(migrated).at("legacyCompatibility") == false && migrated.at("legacy").at("compatibility") == true,
          "Explicit scene-only choice did not switch composition without changing the document");
    attributes["gluteSize"] = "notset";
    Check(model.Evaluate(migrated).at("legacyCompatibility") == true, "Clearing the last scene-only choice lost legacy composition");

    const J independent = {{"mode", "count"}, {"maxResults", 100}, {"scopes", J::array({
        {{"field", "attributes.bustSize"}}, {{"field", "attributes.hipWidth"}}})}};
    const auto search = model.Search(draft, "a", independent);
    const auto bSearch = model.Search(draft, "b", independent);
    Check(search.at("independentCardinality") == "16", "Neutral value disabled analytical counting");
    Check(search.at("countExact") == true && search.at("rawCount") == "16" && search.at("effectiveCount") == "16" &&
          bSearch.at("countExact") == true && bSearch.at("effectiveCount") == "4",
          "Morphology solver coupled unrelated axes or ignored a locked neutral value");
    auto contains = independent;
    contains["contains"]["attributes.hipWidth"] = "notset";
    Check(model.Search(draft, "b", contains).at("status") == "UNSAT",
          "A neutral stored choice satisfied effective containment");
    draft["catalogRef"] = "sha256:" + std::string(64, '0');
    Check(model.Rebase(draft) == draft && model.Search(draft, "c", independent).at("status") == "UNKNOWN" &&
          HasDiagnostic(model.Evaluate(draft), "catalog-revision-mismatch"), "A foreign revision was implicitly upgraded");
    std::cout << "2.5.1 rebase, body independence, neutral states, selective copy and scoped CSP passed\n";
}

void ContextRules(const SceneHarness& model, J draft) {
    draft["interactions"] = J::array();
    auto& scene = draft["scene"];
    scene["attributes"] = {{"background", "bedroom"}, {"camera", "exp2-pool-eye-level"}};
    scene.erase("targets");
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "inapplicable", "Pool camera applied without a pool");
    scene["attributes"]["background"] = "exp2-pool-mosaic";
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "effective", "Pool camera was unavailable in a pool setting");

    const J joint = {{"mode", "count"}, {"scopes", J::array({
        {{"field", "attributes.background"}, {"values", J::array({"bedroom", "exp2-pool-mosaic"})}},
        {{"field", "attributes.camera"}, {"values", J::array({"exp2-pool-eye-level", "high"})}}})}};
    auto report = model.Search(draft, "$scene", joint);
    Check(report.at("status") == "SAT" && report.at("countExact") == true && report.at("effectiveCount") == "3" &&
          report.at("pruned") == 1, "Contextual CSP did not test jointly assigned values");
    scene["attributes"] = {{"composition", "mascot"}, {"camera", "portrait"}};
    scene["targets"] = {{"composition", {{"kind", "character"}, {"id", "a"}}}, {"camera", {{"kind", "character"}, {"id", "b"}}}};
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "effective", "Camera inherited another actor's crop constraint");
    scene["targets"]["camera"]["id"] = "a";
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "inapplicable", "Portrait cropped a mascot target");
    scene["attributes"] = {{"background", "bedroom"}, {"camera", "exp2-seated-editorial"}};
    draft["characters"]["a"]["pose"]["prefabId"] = "ed-stool";
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "effective", "Independently seated pose did not support a camera");
    scene["targets"]["camera"]["id"] = "b";
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "inapplicable", "Standing target supported a seated camera");
    draft["characters"]["b"]["pose"]["prefabId"] = "unavailable-pose";
    Check(FieldState(model.Evaluate(draft), "$scene", "attributes.camera") == "unknown", "Unresolved pose was treated as incompatible");
    draft["characters"]["a"]["pose"]["prefabId"] = "exp2-pf-sport-pier";
    Check(model.Evaluate(draft).at("effectiveScene").at("characters").at("a").at("actorContext").at("poseContact").at("state")
          == "inapplicable", "Prefab contact applied without its fixture");
    scene["attributes"]["background"] = "exp2-beach-pier";
    Check(model.Evaluate(draft).at("effectiveScene").at("characters").at("a").at("actorContext").at("poseContact").at("state")
          == "effective", "Prefab contact was lost in the matching setting");
    std::cout << "Scene scope, camera, local pose contact and joint contextual search passed\n";
}

void ReplayStudioContext(const SceneHarness& model, const J& base, const J& matrix) {
    std::size_t total = 0;
    for (const auto& row : matrix.at("cases")) {
        auto draft = base;
        const auto field = row.at("field").get<std::string>();
        const auto option = row.at("id");
        draft["interactions"] = J::array();
        draft["activeCharacterIds"] = J::array();
        for (const auto id : {"a", "b", "c"}) draft["characters"][id] = J::object();
        const auto count = row.at("active").get<std::size_t>();
        const std::array ids{"a", "b", "c"};
        for (std::size_t i = 0; i < count; ++i) draft["activeCharacterIds"].push_back(ids.at(i));
        auto& scene = draft["scene"];
        scene = {{"attributes", {{"background", row.at("context")}, {"format", "square"}, {"focus", "scenery"},
            {"camera", field == "composition" && count > 0 ? "full" : "dutch"}}}};
        if (count > 0 && (field == "camera" || field == "focus" || field == "composition")) {
            scene["targets"][field] = {{"kind", "character"}, {"id", ids.at(count - 1)}};
            if (option == "exp2-seated-editorial")
                draft["characters"][ids.at(count - 1)]["pose"] = {{"prefabId", "ed-stool"}};
        }
        scene["attributes"][field] = field == "beachProps" ? J::array({option}) : option;
        const auto outcome = row.at("outcome").get<std::string>();
        const auto actual = FieldState(model.Evaluate(draft), "$scene", "attributes." + field);
        const auto expected = outcome == "emitted" ? "effective" : outcome == "diagnosed" ? "inapplicable" : outcome;
        if (actual != expected)
            throw std::runtime_error("Studio context mismatch for " + field + "/" + option.get<std::string>() +
                " at " + std::to_string(count) + " actors: " + actual + " vs " + expected);
        ++total;
    }
    std::cout << "Matched Studio contextual evidence: " << total << " cases\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        Check(argc >= 4 && argc <= 6, "Expected scene catalog, cumulative graph, fixtures and optional previous graph and Studio context evidence");
        const std::filesystem::path directory = argv[1], fixtures = argv[3];
        const auto stable = Graph::Load(argv[2]);
        const auto catalog = ReadSceneJson(directory / "manifest.json");
        const SceneHarness model(directory);
        const auto graph = model.Projection();
        const auto draft = ReadSceneJson(fixtures / "scene.json");
        Check(model.Rebase(draft).at("catalogRef") == catalog.at("catalogRef"), "Fixture cannot be rebased onto this catalog");
        const auto legacy = ReadSceneJson(fixtures / "legacy.json");
        Lifecycle(model, draft);
        Rules(model, draft);
        MigrationAndSearch(model, draft, legacy);
        StudioRevision(model, draft, catalog, legacy);
        ContextRules(model, draft);
        IdentityAndLayout(stable, graph);
        CheckAppendedPrefab(graph);
        if (argc == 6) IdentityAndLayout(Graph::Load(argv[4]), graph);
        if (argc >= 5) ReplayStudioContext(model, draft, ReadSceneJson(argv[argc - 1]));
        std::cout << "PASS scene N, scope isolation, migration, coverage, resources and relations\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
