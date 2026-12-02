#pragma once

#include "Graph.hpp"

#include <pixie/core/Spatial3D.hpp>
#include <span>

namespace explorer {
struct Box {
    pxVec3 low, high;
    pxVec3 Center() const { return (low + high) * 0.5; }
    pxVec3 Extent() const { return high - low; }
};

struct Placement {
    pxVec3 position;
    Box volume;
    double radius;
    std::size_t aggregation;
};

std::vector<Placement> Arrange(const Graph& graph);
void ValidateLayout(const Graph& graph, const std::vector<Placement>& layout);
std::optional<Vertex> Pick(const std::vector<Placement>& layout, const pixie::Ray3D& ray,
                           std::span<const Vertex> representatives = {});
}  // namespace explorer
