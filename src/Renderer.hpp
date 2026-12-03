#pragma once

#include "Navigation.hpp"
#include "ManualEditor.hpp"

#include <pixie/render/2d/ShapeRenderer.hpp>
#include <pixie/render/2d/TextRenderer.hpp>
#include <pixie/render/3d/MeshRenderer3D.hpp>

#include <array>
#include <deque>
#include <string_view>

namespace explorer {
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
    void ResetFrame();
};

class Renderer {
public:
    Renderer(const Graph& graph, const SemanticMap& map, ScaleRenderTrace* trace = nullptr);
    ~Renderer();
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
    void UpdateScene(const SceneHierarchy& hierarchy);
    void UpdateOverlay(std::optional<VisibleRelation> highlight, const SceneHierarchy& hierarchy, bool sceneChanged);
    void UpdateSceneLinks(const ManualEditor* manual, const SceneHierarchy& hierarchy, bool sceneChanged);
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
    std::deque<pixie::MeshBuffer3D> sceneMeshes_, connectionMeshes_, neighborMeshes_;
    std::vector<pixie::MeshDraw3D> sceneDraws_, connectionDraws_, neighborDraws_;
    std::vector<VisibleRelation> connections_;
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
    std::size_t previousHierarchyRevision_ = NoItem;
    std::size_t previousManualRevision_ = NoItem;
    std::optional<VisibleRelation> highlighted_;
    int previousWidth_ = 0;
    int scrollLimit_ = 0;
};

void CaptureFrame(const std::filesystem::path& file, pixie::FramebufferSize size);
}  // namespace explorer
