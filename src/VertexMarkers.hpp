#pragma once

#include "Renderer.hpp"

namespace explorer {
class VertexMarkers {
public:
    explicit VertexMarkers(std::size_t count) : markers_(count) {}
    ~VertexMarkers();

    void Set(Vertex vertex, const Placement& placement, pxVec3f color);
    void Move(Vertex vertex, pxVec3 position);
    void Create();
    void Update(std::span<const Vertex> representatives, ScaleRenderTrace* trace, bool positionsChanged = false);
    void Draw(const pixie::View& view, Vertex selected) const;

    std::size_t Visible() const { return visible_; }
    std::size_t BufferBytes() const { return markers_.size() * sizeof(Marker); }
    std::size_t CpuBytes() const { return (markers_.capacity() + visibleMarkers_.capacity()) * sizeof(Marker); }

private:
    struct Marker {
        glm::vec4 sphere;
        pxVec3f color;
        std::uint32_t vertex;
    };

    pixie::ShaderProgram program_;
    GLuint array_ = 0, buffer_ = 0;
    std::vector<Marker> markers_, visibleMarkers_;
    std::size_t visible_ = 0;
};
}  // namespace explorer
