#pragma once

#include "Navigation.hpp"
#include "ManualEditor.hpp"
#include "ConfigurationPanel.hpp"
#include <nlohmann/json.hpp>

#include <pixie/render/2d/ShapeRenderer.hpp>
#include <pixie/render/2d/TextRenderer.hpp>
#include <pixie/render/3d/MeshRenderer3D.hpp>

#include <array>
#include <deque>
#include <memory>
#include <string_view>

namespace explorer {
using SceneJson = nlohmann::json;
inline constexpr int GraphHeaderHeight = 109;
inline constexpr int GraphFooterHeight = 47;
int PanelWidth(int framebufferWidth);
pxColorRgba RelationColor(std::string_view type);

struct ScaleRenderTrace {
    double layoutMs = 0;
    double markersBuildMs = 0, markersUploadMs = 0;
    double hierarchyBuildMs = 0, hierarchyUploadMs = 0;
    double linksFilterMs = 0, linksBuildMs = 0, linksUploadMs = 0;
    double prepareMs = 0, submit3dMs = 0, submitUiMs = 0;
    std::size_t markers = 0, hierarchyEdges = 0, semanticEdges = 0;
    std::size_t sceneTriangles = 0, semanticTriangles = 0;
    std::size_t rebuiltTriangles = 0, uploadedBytes = 0, uploadedBatches = 0;
    std::size_t visitedBatches = 0, changedRepresentatives = 0;
    std::size_t cacheCpuBytes = 0, visibilityIndexBytes = 0;
    std::size_t baseGeometryBytes = 0, partialGeometryBytes = 0, visibleBatches = 0;
    void ResetFrame();
};

class SceneGeometry;

class Renderer {
public:
    Renderer(const Graph& graph, const SemanticMap& map, ScaleRenderTrace* trace = nullptr);
    ~Renderer();
    void SetConstraints(const ConstraintSession& session) { constraints_ = &session; }
    void SetSearch(const ConfigurationPanel& search) { search_ = &search; }
    void SetSceneProjection(const SceneJson& scene) { sceneProjection_ = &scene; }
    void Draw(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size,
              const ManualEditor* manual = nullptr);
    std::optional<Action> Target(pxPoint point) const;
    std::optional<pxPoint> ControlPoint(Action action) const;
    const Placement& Place(Vertex vertex) const { return layout_.at(vertex); }
    std::optional<Vertex> PickVertex(const pixie::Ray3D& ray, const SceneHierarchy& hierarchy) const {
        return Pick(layout_, ray, hierarchy.Representatives());
    }
    std::optional<Vertex> FollowTarget(const SemanticBrowser& browser) const;
    int ScrollLimit() const { return scrollLimit_; }

private:
    struct Row {
        std::string text;
        pxColorRgba color;
        std::optional<Action> action;
        bool heading = false;
    };
    struct Hit {
        double x, y, width, height;
        Action action;
    };

    void BuildPanel(const SemanticBrowser& browser, int width, const ManualEditor* manual);
    void DrawPanel(const SemanticBrowser& browser, pixie::FramebufferSize size, const ManualEditor* manual);
    void DrawMapLabels(const Navigation& camera, const SemanticBrowser& browser, pixie::FramebufferSize size);
    void UpdateOverlay(std::optional<VisibleRelation> highlight, const SceneHierarchy& hierarchy);
    void UpdateNeighborhood(Vertex origin, const ManualEditor* manual, const SceneHierarchy& hierarchy);
    void Label(std::string_view text, double x, double y, int size, pxColorRgba color);
    void Rect(double x, double y, double width, double height, pxColorRgba color);
    void Button(std::string_view label, double x, double y, double width, Action action, bool enabled = true);
    void Ring(pxPoint point, float radius, pxColorRgba color);

    const Graph& graph_;
    const SemanticMap& map_;
    ScaleRenderTrace* trace_;
    const std::vector<Placement> layout_;
    const std::size_t derivedCount_;
    pixie::MeshRenderer3D meshRenderer_;
    std::unique_ptr<SceneGeometry> geometry_;
    std::deque<pixie::MeshBuffer3D> neighborMeshes_;
    std::vector<pixie::MeshDraw3D> neighborDraws_;
    Neighborhood neighborhood_;
    pixie::MeshBuffer3D relationMesh_, selectionVolume_;
    pixie::ShapeRenderer shapes_;
    pixie::SpriteRenderer sprites_;
    pixie::TextRenderer text_;
    std::optional<pixie::Font> font_;
    std::vector<Row> rows_;
    std::vector<Hit> hits_;
    std::optional<BrowseView> previousView_;
    const ManualEditor* previousManual_ = nullptr;
    const ConstraintSession* constraints_ = nullptr;
    const ConfigurationPanel* search_ = nullptr;
    const SceneJson* sceneProjection_ = nullptr;
    bool previousSceneVisible_ = false;
    bool previousRulesVisible_ = false;
    std::size_t previousRuleScope_ = NoItem, previousRuleRevision_ = NoItem;
    std::size_t previousSearchRevision_ = NoItem;
    std::size_t previousHierarchyRevision_ = NoItem;
    std::size_t previousManualRevision_ = NoItem;
    std::optional<VisibleRelation> highlighted_;
    std::optional<std::pair<Vertex, Vertex>> highlightEndpoints_;
    int previousWidth_ = 0;
    int scrollLimit_ = 0;
};

void CaptureFrame(const std::filesystem::path& file, pixie::FramebufferSize size);
}  // namespace explorer
