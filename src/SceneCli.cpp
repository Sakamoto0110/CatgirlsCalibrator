#include "SceneModel.hpp"

#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

using namespace explorer;

int main(int argc, char** argv) {
    try {
        if (argc < 4 || argc > 5) throw std::invalid_argument(
            "Usage: catgirl-scene25 <scene-catalog-directory> <evaluate|rebase|migrate|query|edit> <input.json> [request.json]");
        const std::filesystem::path catalog = argv[1];
        const auto manifest = ReadSceneJson(catalog / "manifest.json");
        const auto graph = Graph::Load(catalog / "graph.json");
        const auto rules = ReadSceneJson(catalog / "scene25.json");
        const SceneModel model(graph, rules, manifest.at("catalogRef"));
        auto draft = ReadSceneJson(argv[3]);
        const std::string_view command(argv[2]);
        const auto request = argc == 5 ? ReadSceneJson(argv[4]) : SceneJson::object();
        SceneJson output;
        if (command == "evaluate") output = model.Evaluate(draft);
        else if (command == "rebase") output = model.Rebase(draft);
        else if (command == "migrate") {
            output = model.Migrate(draft, request.value("characterId", "legacy-character"),
                                   request.value("sourceCatalogRef", ""));
        } else if (command == "query") output = model.Search(draft, request.at("owner"), request);
        else if (command == "edit") {
            draft = model.Rebase(draft);
            if (draft.at("catalogRef") != manifest.at("catalogRef"))
                throw std::invalid_argument("Catalog revision mismatch");
            SceneJson report;
            const auto op = request.at("operation").get<std::string>();
            if (op == "copyTraits")
                report = model.CopyTraits(draft, request.at("sourceId"), request.at("targetId"), request.at("fields"));
            else if (op == "action") model.ChangeAction(draft, request.at("characterId"), request.at("actionId"));
            else if (op == "interactionType") model.ChangeInteractionType(draft, request.at("interactionId"), request.at("typeId"));
            else if (op == "activate") {
                draft["activeCharacterIds"] = request.at("activeCharacterIds");
                if (draft.contains("legacy") && draft.at("activeCharacterIds").size() != 1)
                    draft["legacy"]["compatibility"] = false;
            } else if (op == "rename") {
                draft.at("characters").at(request.at("characterId").get<std::string>())["alias"] = request.at("alias");
            } else if (op == "createCharacter") report = model.NewCharacter(draft, request.at("id"), request.value("alias", ""));
            else if (op == "removeCharacter") report = model.RemoveCharacter(draft, request.at("id"));
            else if (op == "preset") draft = model.ApplyPreset(draft, request.at("presetId"), request.at("roles"), request.at("instanceId"));
            else if (op == "promote" && draft.contains("legacy")) draft["legacy"]["compatibility"] = false;
            else throw std::invalid_argument("Unsupported scene edit");
            output = {{"draft", draft}, {"report", report}, {"evaluation", model.Evaluate(draft)}};
        } else throw std::invalid_argument("Unknown scene command");
        std::cout << output.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Scene25: " << error.what() << '\n';
        return 1;
    }
}
