#pragma once

#include "AnchorRouting.hpp"
#include "Navigation.hpp"
#include "ManualEditor.hpp"
#include "ConfigurationPanel.hpp"
#include "EdgePass.hpp"
#include <nlohmann/json.hpp>

#include <pixie/render/2d/ShapeRenderer.hpp>
#include <pixie/render/2d/TextRenderer.hpp>
#include <pixie/render/3d/MeshRenderer3D.hpp>

#include <array>
#include <memory>
#include <string_view>

namespace explorer {
using SceneJson = nlohmann::json;
inline constexpr int GraphHeaderHeight = 109;
inline constexpr int GraphFooterHeight = 47;
inline constexpr int OverviewTopInset = GraphHeaderHeight + 28;
inline constexpr int OverviewBottomInset = GraphFooterHeight + 16;
int PanelWidth(int framebufferWidth);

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
class ClusterLayout;
class SemanticRegions;
class WeightedInspection;
class Connections;
class DrawSimulation;

// Canonical vertex roles remain available to other passes independently of folds.
class NodeSelection {
public:
    enum Role : std::uint32_t { Selected = 1, Neighbor = 2, Ancestor = 4 };

    Vertex Current() const { return selected_; }
    std::span<const std::uint32_t> Roles() const { return roles_; }
    std::uint32_t RolesFor(Vertex vertex) const { return roles_.empty() ? 0u : roles_.at(vertex); }

private:
    friend class Renderer;
    bool Update(const Graph& graph, Vertex selected, const ManualEditor* manual);

    Vertex selected_ = NoItem;
    const ManualEditor* manual_ = nullptr;
    std::size_t manualRevision_ = NoItem;
    std::vector<std::uint32_t> roles_;
};

class Renderer {
public:
    Renderer(const Graph& graph, const SemanticMap& map, pixie::FramebufferSize viewport,
             ScaleRenderTrace* trace, bool referenceLayout, std::filesystem::path clusterPath = {});
    ~Renderer();
    void SetConstraints(const ConstraintSession& session) { constraints_ = &session; }
    void SetSearch(const ConfigurationPanel& search) { search_ = &search; }
    void SetSceneProjection(const SceneJson& scene) { sceneProjection_ = &scene; }
    void SetWeightedInspection(WeightedInspection& inspection) { weighted_ = &inspection; }
    void ApplyWeightedAction(Action action);
    void SetConnections(Connections& connections) { connections_ = &connections; }
    Connections* ConnectionInspector() const { return connections_; }
    void SetDrawSimulation(DrawSimulation& simulation) { drawSimulation_ = &simulation; }
    DrawSimulation* DrawInspector() const { return drawSimulation_; }
    bool DrawInspectorActive(const SemanticBrowser& browser) const;
    bool DrawInspectorOpen(const SemanticBrowser& browser) const;
    void ShowDrawInspector(bool open) { drawOpen_ = open; }
    std::optional<Box> DrawBounds(const SceneHierarchy& hierarchy, Vertex endpoint) const;
    bool HasDrawStrokes() const { return !drawEdges_.Empty(); }
    void ToggleVolumeOutlines() { volumeOutlinesVisible_ = !volumeOutlinesVisible_; }
    bool VolumeOutlinesVisible() const { return volumeOutlinesVisible_; }
    void ToggleOverviewEdges() { overviewEdgesVisible_ = !overviewEdgesVisible_; }
    bool OverviewEdgesVisible() const { return overviewEdgesVisible_; }
    void Draw(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size,
              const ManualEditor* manual = nullptr);
    std::optional<Action> Target(pxPoint point) const;
    std::optional<pxPoint> ControlPoint(Action action) const;
    std::optional<pxPoint> ConnectionWeightPoint(double fraction) const;
    bool BeginConnectionWeightDrag(pxPoint point);
    bool DraggingConnectionWeight() const { return connectionWeightDrag_.has_value(); }
    void DragConnectionWeight(pxPoint point);
    void EndConnectionWeightDrag() { connectionWeightDrag_.reset(); }
    std::optional<Vertex> ClusterHandle(pxPoint point) const;
    std::optional<pxPoint> ClusterHandlePoint(Vertex source) const;
    bool BeginClusterDrag(pxPoint point);
    bool DraggingCluster() const { return clusterDrag_.has_value(); }
    void DragCluster(pxPoint point, bool depth, const Navigation& navigation);
    std::optional<Vertex> EndClusterDrag(bool cancel = false);
    void ScaleCluster(Vertex source, double notches);
    void ResetCluster(Vertex source);
    void ResetClusters();
    void ResetNavigation(Navigation& navigation) const;
    Navigation MakeNavigation() const;
    void DrawNodeMarkers(const pixie::View& view) const;
    const NodeSelection& NodeContext() const { return nodeSelection_; }
    const Placement& Place(Vertex vertex) const { return layout_.at(vertex); }
    std::optional<Vertex> PickVertex(const pixie::Ray3D& ray, const SceneHierarchy& hierarchy) const {
        return Pick(layout_, ray, hierarchy.Representatives());
    }
    std::optional<Vertex> FollowTarget(const SemanticBrowser& browser) const;
    const AnchorRouting* Anchors() const;
    const std::optional<AnchorRoute>& InspectedAnchors() const { return inspectedAnchors_; }
    std::span<const BundleCorridor> BundleCorridors(EdgeLayer layer = EdgeLayer::Base) const;
    void DrawBundleEvidence(const pixie::View& view, std::size_t corridor, EdgeLayer layer) const;
    std::size_t IncidentRelationCount() const { return incidentRelationCount_; }
    std::size_t IncidentStrokeCount() const { return incidentEdges_.Size(); }
    std::size_t HighlightStrokeCount() const { return relationEdges_.Size(); }
    bool HasHighlightedPath() const { return highlighted_.has_value(); }
    int ScrollLimit() const { return scrollLimit_; }

private:
    struct Row {
        std::string text;
        pxColorRgba color;
        std::optional<Action> action;
        bool heading = false;
        bool slider = false;
    };
    struct Hit {
        double x, y, width, height;
        Action action;
        bool clusterHandle = false;
        bool Contains(pxPoint point) const {
            return point.x >= x && point.x < x + width && point.y >= y && point.y < y + height;
        }
    };
    struct WeightSlider {
        double left, right, y;
    };
    std::optional<WeightSlider> connectionWeightSlider_, connectionWeightDrag_;
    struct ClusterDrag {
        Vertex source;
        pxPoint last;
        bool moved = false;
    };

    void ClusterChanged(Vertex source);
    void BuildPanel(const SemanticBrowser& browser, int width, const ManualEditor* manual);
    void BuildDrawPanel(int width);
    void UpdateDrawOverlay(const SceneHierarchy& hierarchy);
    void BuildConnectionsPanel(const SemanticBrowser& browser, int width);
    void BuildEditableConnectionsPanel(const SemanticBrowser& browser, int width);
    void DrawConnectionWeightSlider(int left, int panel, int y);
    void DrawPanel(const SemanticBrowser& browser, pixie::FramebufferSize size, const ManualEditor* manual);
    void DrawMapLabels(const Navigation& camera, const SemanticBrowser& browser, pixie::FramebufferSize size);
    void DrawRegionLabels(const Navigation& camera, const SemanticBrowser& browser, std::span<const pxPoint> poles);
    void UpdateOverlay(std::optional<VisibleRelation> highlight, const SceneHierarchy& hierarchy,
                       std::optional<double> weight);
    void UpdateIncident(Vertex selected, const ManualEditor* manual, const SceneHierarchy& hierarchy);
    void Label(std::string_view text, double x, double y, int size, pxColorRgba color);
    void Rect(double x, double y, double width, double height, pxColorRgba color);
    void Button(std::string_view label, double x, double y, double width, Action action, bool enabled = true,
                bool active = false);
    void Ring(pxPoint point, float radius, pxColorRgba color);

    NodeSelection nodeSelection_;
    const Graph& graph_;
    const SemanticMap& map_;
    ScaleRenderTrace* trace_;
    bool volumeOutlinesVisible_ = true;
    bool overviewEdgesVisible_ = true;
    const bool connected_;
    std::vector<Placement> layout_;
    std::unique_ptr<ClusterLayout> clusterLayout_;
    std::optional<ClusterDrag> clusterDrag_;
    std::vector<Vertex> editedClusters_;
    const std::size_t derivedCount_;
    pixie::MeshRenderer3D meshRenderer_;
    std::unique_ptr<SemanticRegions> regions_;
    std::unique_ptr<SceneGeometry> geometry_;
    std::vector<const EdgeBuffer*> outlineDraws_;
    EdgePass edges_;
    EdgeBuffer incidentEdges_, relationEdges_, drawEdges_;
    EdgeBundles incidentBundles_, relationBundle_;
    std::vector<AnchorRef> incidentAnchors_;
    std::size_t incidentRelationCount_ = 0;
    pixie::MeshBuffer3D selectionVolume_;
    EdgeBuffer selectionOutline_;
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
    WeightedInspection* weighted_ = nullptr;
    Connections* connections_ = nullptr;
    DrawSimulation* drawSimulation_ = nullptr;
    bool drawOpen_ = false;
    std::size_t previousDrawRevision_ = NoItem, previousDrawOverlayRevision_ = NoItem;
    std::size_t previousConnectionRevision_ = NoItem;
    std::size_t previousWeightedRevision_ = NoItem;
    bool previousSceneVisible_ = false;
    bool previousRulesVisible_ = false;
    std::size_t previousRuleScope_ = NoItem, previousRuleRevision_ = NoItem;
    std::size_t previousSearchRevision_ = NoItem;
    std::size_t previousHierarchyRevision_ = NoItem;
    std::size_t previousSidebarRevision_ = NoItem;
    std::size_t previousManualRevision_ = NoItem;
    std::optional<VisibleRelation> highlighted_;
    std::optional<double> highlightedWeight_;
    std::optional<AnchorRoute> inspectedAnchors_;
    std::optional<std::pair<Vertex, Vertex>> highlightEndpoints_;
    int previousWidth_ = 0;
    int scrollLimit_ = 0;
};

void CaptureFrame(const std::filesystem::path& file, pixie::FramebufferSize size);
}  // namespace explorer
