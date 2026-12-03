#include "SceneModel.hpp"
#include "Layout.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace explorer;
using J = SceneJson;

namespace {
void Check(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }

bool HasDiagnostic(const J& result, std::string_view code) {
    return std::ranges::any_of(result.at("diagnostics"), [&](const J& row) {
        return row.at("code").get_ref<const std::string&>() == code;
    });
}

bool Rejects(const SceneModel& model, J input) {
    try { (void)model.Evaluate(input); return false; }
    catch (const std::exception&) { return true; }
}

void IdentityAndLayout(const Graph& stable, const Graph& expanded) {
    const auto old = Arrange(stable), now = Arrange(expanded);
    ValidateLayout(expanded, now);
    for (Vertex i = 0; i < stable.nodes.size(); ++i) {
        const auto& before = old[i];
        const auto& after = now.at(expanded.ids.at(stable.At(i).id));
        Check(before.position == after.position && before.volume.low == after.volume.low &&
              before.volume.high == after.volume.high && before.radius == after.radius,
              "Experimental scene displaced a canonical 2.0 vertex");
    }
    Check(expanded.ids.contains("scene25#/k:actions/id:read") &&
          expanded.ids.contains("scene25#/k:responseTypes/id:wave-back"), "New vocabularies lack canonical graph vertices");
    std::cout << "unchanged positions and volumes: " << stable.nodes.size() << '\n';
}

void Lifecycle(const SceneModel& model, J draft) {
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
    try { (void)model.ResolveCharacter(draft, " avery "); }
    catch (const std::invalid_argument&) { ambiguous = true; }
    Check(ambiguous && model.ResolveCharacter(draft, "b") == "b", "Alias ambiguity was resolved silently");
    draft["characters"]["b"]["alias"] = "{{hairColor}}";
    Check(model.Evaluate(draft).at("effectiveScene").at("characters").at("b").at("alias") == "{{hairColor}}",
          "Alias was expanded as code");
    const auto report = model.CopyTraits(draft, "a", "b", {"attributes.hairColor", "attributes.species"});
    draft["characters"]["a"]["attributes"]["hairColor"] = "platinum";
    Check(report.at("copied") == J::array({"attributes.hairColor"}) && report.at("locked") == J::array({"attributes.species"}) &&
          draft.at("characters").at("b").at("attributes").at("hairColor") == "honey", "Selective copy was not a snapshot");
    (void)model.NewCharacter(draft, "d", "New");
    Check(draft.at("characters").at("d").at("attributes").empty(), "A new character copied an existing one");
    const auto lost = model.RemoveCharacter(draft, "b");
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

void Rules(const SceneModel& model, J draft) {
    auto& a = draft["characters"]["a"];
    model.ChangeAction(draft, "a", "photograph");
    Check(a.at("action").at("action2Id").is_null() &&
          a.at("action").at("retainedAction2").at("read") == "turn-page", "Complement did not suspend after action switch");
    model.ChangeAction(draft, "a", "read");
    Check(a.at("action").at("action2Id") == "turn-page", "Returning to an action lost its complement");
    model.ChangeAction(draft, "a", J{});
    a["action"]["action2Id"] = "turn-page";
    Check(HasDiagnostic(model.Evaluate(draft), "complement-without-action"), "An orphan complement stayed active");
    model.ChangeAction(draft, "a", "read");
    a["attributes"]["idlePose"] = "behind";
    Check(HasDiagnostic(model.Evaluate(draft), "action-requirements"), "An incompatible pose did not produce a diagnostic");
    a["attributes"]["idlePose"] = "front";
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

void MigrationAndSearch(const SceneModel& model, const J& draft, const J& legacy) {
    const auto migrated = model.Migrate(legacy, "old-id", "cumulative-2.0");
    const auto loaded = J::parse(migrated.dump());
    Check(loaded.at("legacy").at("source") == legacy && model.Evaluate(loaded).at("legacyCompatibility") == true &&
          loaded.at("scene").at("attributes").at("sceneAccentColor") == "teal" &&
          loaded.at("characters").at("old-id").at("locks").size() == 2,
          "Legacy migration lost the source, scoped locks or background color");
    const auto preset = model.ApplyPreset(draft, "shore-conversation", {{"speaker", "new-a"}, {"listener", "new-b"}}, "new");
    Check(preset.at("characters").size() == 5 &&
          preset.at("interactions").back().at("targetId") == "new-b" &&
          preset.at("interactions").back().at("id") == "new:greeting", "Preset role IDs were not remapped");
    const J q = {{"mode", "count"}, {"scopes", J::array({{{"field", "attributes.idlePose"},
        {"values", J::array({"front", "behind"})}}})}};
    const auto a = model.Search(draft, "a", q), b = model.Search(draft, "b", q);
    Check(a.at("effectiveCount") == "1" && b.at("effectiveCount") == "2" &&
          a.at("countExact") == true && b.at("countExact") == true, "Instanced CSP did not enforce the owner-local action rule");
    auto cancelled = q;
    cancelled["cancel"] = true;
    Check(model.Search(draft, "a", cancelled).at("status") == "UNKNOWN", "Cancelled search claimed a proof");
    auto require = J{{"scopes", J::array({{{"field", "outfit.slots.legs.pieceId"}}})},
        {"contains", {{"outfit.slots.legs.pieceId", "thighhigh"}}}};
    Check(model.Search(draft, "a", require).at("status") == "UNSAT", "A raw legwear lock satisfied effective containment");
    auto unresolved = draft;
    unresolved["characters"]["a"]["action"] = {{"actionId", "walk"}};
    Check(HasDiagnostic(model.Evaluate(unresolved), "action-coverage-unknown"), "Unmodeled action was treated as decided");
    std::cout << "owner-local exact counts: A=1; B=2; hidden containment UNSAT; cancellation UNKNOWN\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        Check(argc == 4, "Expected scene catalog, cumulative graph and fixture directory");
        const std::filesystem::path directory = argv[1], fixtures = argv[3];
        const auto graph = Graph::Load(directory / "graph.json");
        const auto stable = Graph::Load(argv[2]);
        IdentityAndLayout(stable, graph);
        const auto rules = ReadSceneJson(directory / "scene25.json");
        const auto catalog = ReadSceneJson(directory / "manifest.json");
        const SceneModel model(graph, rules, catalog.at("catalogRef"));
        const auto draft = ReadSceneJson(fixtures / "scene.json");
        Check(draft.at("catalogRef") == catalog.at("catalogRef"), "Fixture references a different catalog snapshot");
        Lifecycle(model, draft);
        Rules(model, draft);
        MigrationAndSearch(model, draft, ReadSceneJson(fixtures / "legacy.json"));
        std::cout << "PASS scene N, scope isolation, migration, coverage, resources and relations\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
