#pragma once

#include "Renderer.hpp"

namespace explorer {
enum class MarkerShape : std::uint32_t { Sphere, HexagonalPrism, Octahedron };

inline MarkerShape ShapeOf(const Node& node) {
    if (node.children.empty()) return MarkerShape::Sphere;
    return node.kind == "property" ? MarkerShape::Octahedron : MarkerShape::HexagonalPrism;
}

class VertexMarkers {
public:
    explicit VertexMarkers(std::size_t count) : markers_(count) {}
    ~VertexMarkers();

    void Set(Vertex vertex, const Placement& placement, pxVec3f color, const Node& node);
    void Move(Vertex vertex, pxVec3 position);
    void Create();
    void Update(std::span<const Vertex> representatives, ScaleRenderTrace* trace, bool positionsChanged = false);
    void UpdateSelection(std::span<const std::uint32_t> roles, ScaleRenderTrace* trace);
    void Draw(const pixie::View& view, Vertex selected) const;

    std::size_t Visible() const { return visible_; }
    std::size_t BufferBytes() const { return markers_.size() * (sizeof(Marker) + sizeof(std::uint32_t)); }
    std::size_t CpuBytes() const { return (markers_.capacity() + visibleMarkers_.capacity()) * sizeof(Marker); }

private:
    struct Marker {
        glm::vec4 sphere;
        pxVec3f color;
        std::uint32_t vertex;
        MarkerShape shape;
    };

    pixie::ShaderProgram program_;
    GLuint array_ = 0, buffer_ = 0, selectionBuffer_ = 0;
    std::vector<Marker> markers_, visibleMarkers_;
    std::size_t visible_ = 0;
};
}  // namespace explorer
