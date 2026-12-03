#pragma once

#include "Renderer.hpp"

namespace explorer {
pxVec3f SourceColor(std::size_t index);
pxVec3f ToMeshColor(pxColorRgba color);
void Beam(pixie::Mesh3D& mesh, pxVec3 a, pxVec3 b, double width);
void Outline(pixie::Mesh3D& mesh, const Box& box, double width);
pixie::MeshDraw3D DrawMesh(const pixie::MeshBuffer3D& mesh, pxVec3f color);

class SceneGeometry {
public:
    SceneGeometry(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout, ScaleRenderTrace* trace);
    ~SceneGeometry();

    void Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged);
    std::span<const pixie::MeshDraw3D> SceneDraws() const;
    std::span<const pixie::MeshDraw3D> LinkDraws() const;

private:
    struct Cache;
    std::unique_ptr<Cache> cache_;
};
}  // namespace explorer
