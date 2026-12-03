#pragma once

#include "ConfigurationSearch.hpp"

#include <nlohmann/json.hpp>
#include <map>
#include <stop_token>

namespace explorer {
using SceneJson = nlohmann::json;

struct SceneBudget {
    std::size_t characters = 256;
    std::size_t interactions = 4096;
};

SceneJson ReadSceneJson(const std::filesystem::path& path);

class SceneModel {
public:
    SceneModel(const Graph& graph, const SceneJson& rules, std::string catalogRef, SceneBudget budget = {});
    SceneJson Rebase(const SceneJson& draft) const;
    SceneJson Evaluate(const SceneJson& draft) const;
    SceneJson Migrate(const SceneJson& selection, std::string_view characterId, std::string_view sourceCatalogRef) const;
    SceneJson NewCharacter(SceneJson& draft, std::string_view id, std::string_view alias) const;
    SceneJson RemoveCharacter(SceneJson& draft, std::string_view id) const;
    std::string ResolveCharacter(const SceneJson& draft, std::string_view input) const;
    SceneJson CopyTraits(SceneJson& draft, std::string_view sourceId, std::string_view targetId,
                         const std::vector<std::string>& fields) const;
    void ChangeAction(SceneJson& draft, std::string_view id, const SceneJson& actionId) const;
    void ChangeInteractionType(SceneJson& draft, std::string_view id, std::string_view typeId) const;
    SceneJson ApplyPreset(const SceneJson& draft, std::string_view presetId,
                         const std::map<std::string, std::string>& roleIds, std::string_view instanceId) const;
    // A query fixes the context of every other participant. Applicable
    // declared predicates constrain this owner. The worker never edits the draft.
    SceneJson Search(const SceneJson& draft, std::string_view owner, const SceneJson& query,
                     std::stop_token stop = {}) const;

private:
    const Dimension* Axis(std::string_view field) const;
    std::optional<Vertex> Choice(const Dimension& axis, const SceneJson& value) const;
    std::string SourceChoice(std::string_view field, const SceneJson& value) const;
    std::string DefaultChoice(std::string_view field) const;
    bool SceneOnly(std::string_view field) const;
    bool CanRebase(const SceneJson& draft) const;
    void Validate(const SceneJson& draft) const;
    const Graph& graph_;
    const SceneJson& rules_;
    std::string catalogRef_;
    SceneBudget budget_;
    std::map<std::string, const Dimension*, std::less<>> axes_;
};
}  // namespace explorer
