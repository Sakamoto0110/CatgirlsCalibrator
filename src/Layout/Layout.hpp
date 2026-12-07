#pragma once

#include "Graph.hpp"

#include <pixie/core/Spatial3D.hpp>
#include <span>

namespace pixie { struct FramebufferSize; }

namespace explorer {
struct Box {
    pxVec3 low, high;
    pxVec3 Center() const { return (low + high) * 0.5; }
    pxVec3 Extent() const { return high - low; }
};

struct ClusterSphere {
    pxVec3 center{0.0};
    double radius = 0.0;
    Box Bounds() const { return {center - pxVec3(radius), center + pxVec3(radius)}; }
};

struct Placement {
    pxVec3 position;
    Box volume;
    double radius;
    std::size_t aggregation;
    ClusterSphere cluster;
};

std::vector<Placement> Arrange(const Graph& graph);
std::vector<Placement> ArrangeConnected(const Graph& graph, pixie::FramebufferSize viewport,
                                        int topInset, int bottomInset);
void ValidateLayout(const Graph& graph, const std::vector<Placement>& layout);
std::optional<Vertex> Pick(const std::vector<Placement>& layout, const pixie::Ray3D& ray,
                           std::span<const Vertex> representatives = {});
}  // namespace explorer
