#pragma once

#include "Renderer.hpp"

namespace explorer {
pxVec3f SourceColor(std::size_t index);
pxVec3f ToMeshColor(pxColorRgba color);
void Beam(pixie::Mesh3D& mesh, pxVec3 a, pxVec3 b, double width);
void Outline(pixie::Mesh3D& mesh, const Box& box, double width);
void Outline(std::vector<EdgeSegment>& segments, const ClusterSphere& sphere, pxVec3f color, float width);
pixie::MeshDraw3D DrawMesh(const pixie::MeshBuffer3D& mesh, pxVec3f color);

class SceneGeometry {
public:
    SceneGeometry(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout,
                  ScaleRenderTrace* trace, std::span<const pxVec3f> regionColors);
    ~SceneGeometry();

    void Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged,
                std::span<const Vertex> editedSources);
    std::span<const pixie::MeshDraw3D> VolumeDraws() const;
    std::span<const EdgeBuffer* const> OutlineDraws() const;
    std::span<const EdgeBuffer* const> EdgeDraws() const;
    const EdgeBundles& Bundles() const;
    const AnchorRouting* Anchors() const;
    void UpdateMarkerSelection(std::span<const std::uint32_t> roles);
    void DrawMarkers(const pixie::View& view, Vertex selected) const;
    std::vector<AnchorRef> BuildIncident(Vertex selected, std::span<const VisibleRelation> relations,
                                         const SceneHierarchy& hierarchy, EdgeBuffer& direct, EdgeBundles& routed) const;

private:
    struct Cache;
    std::unique_ptr<Cache> cache_;
};
}  // namespace explorer
