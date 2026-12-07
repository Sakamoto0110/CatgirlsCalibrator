#include "Layout.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace explorer {
namespace {
int LongestAxis(const Box& volume) {
    const auto spans = volume.Extent();
    if (spans.x >= spans.y && spans.x >= spans.z) return 0;
    return spans.y >= spans.z ? 1 : 2;
}

struct Allocation {
    std::size_t first, last;
    Box box;
};

void Subdivide(const std::vector<Vertex>& children, const std::vector<double>& weight,
               const Box& region, std::vector<Placement>& placements) {
    std::vector<double> prefix{0.0};
    for (const auto child : children) prefix.push_back(prefix.back() + weight[child]);
    std::vector<Allocation> allocations{{0, children.size(), region}};
    while (!allocations.empty()) {
        const auto [first, last, box] = allocations.back();
        allocations.pop_back();
        if (last == first + 1) {
            const auto gap = box.Extent() * 0.055;
            placements[children[first]].volume = {box.low + gap, box.high - gap};
            continue;
        }

        const auto half = (prefix[first] + prefix[last]) * 0.5;
        auto middle = static_cast<std::size_t>(std::lower_bound(
            prefix.begin() + first + 1, prefix.begin() + last, half) - prefix.begin());
        middle = std::min(middle, last - 1);
        const auto ratio = (prefix[middle] - prefix[first]) / (prefix[last] - prefix[first]);
        const auto axis = LongestAxis(box);
        const auto cut = box.low[axis] + box.Extent()[axis] * ratio;
        Box left = box, right = box;
        left.high[axis] = cut;
        right.low[axis] = cut;
        allocations.push_back({middle, last, right});
        allocations.push_back({first, middle, left});
    }
}

bool Contains(const Box& box, pxVec3 point) {
    return glm::all(glm::greaterThanEqual(point, box.low)) && glm::all(glm::lessThanEqual(point, box.high));
}

bool Overlaps(const Box& left, const Box& right) {
    return glm::all(glm::lessThan(glm::max(left.low, right.low), glm::min(left.high, right.high)));
}

std::optional<Vertex> ReservedPrefabAddition(const Graph& graph) {
    // The 2.5.2 mirror prefab extends the retained prefab collection. Give its
    // entire subtree a reserved volume while keeping its ordinary graph role.
    const auto collection = graph.ids.find("prefabs#/k:prefabs");
    const auto addition = graph.ids.find("prefabs#/k:prefabs/id:mirror-selfie-full");
    if (collection == graph.ids.end() || addition == graph.ids.end() ||
        !graph.layoutLeafCounts.contains(collection->second))
        return {};
    const auto& prefab = graph.At(addition->second);
    if (prefab.parent != collection->second || prefab.type != "object" || prefab.children.empty())
        return {};
    const auto& siblings = graph.At(collection->second).children;
    if (std::ranges::none_of(siblings, [&](Vertex child) {
            return child != addition->second && !graph.layoutAnnotationLeaves.contains(child);
        }))
        return {};
    return addition->second;
}
}

std::vector<Placement> Arrange(const Graph& graph) {
    const auto reservedPrefab = ReservedPrefabAddition(graph);
    const auto isAnnotation = [&](Vertex vertex) {
        return reservedPrefab == vertex || graph.layoutAnnotationLeaves.contains(vertex);
    };
    std::vector<Vertex> traversal{graph.root};
    traversal.reserve(graph.nodes.size());
    for (std::size_t index = 0; index < traversal.size(); ++index) {
        const auto& children = graph.At(traversal[index]).children;
        traversal.insert(traversal.end(), children.begin(), children.end());
    }
    std::vector<std::size_t> leafCount(graph.nodes.size(), 0);
    std::vector<double> weight(graph.nodes.size(), 1.0);
    std::vector<Placement> placements(graph.nodes.size());
    for (auto iterator = traversal.rbegin(); iterator != traversal.rend(); ++iterator) {
        const auto vertex = *iterator;
        const auto& children = graph.At(vertex).children;
        auto& place = placements[vertex];
        auto& leaves = leafCount[vertex];
        if (children.empty()) leaves = 1;
        for (const auto child : children) {
            if (!isAnnotation(child)) leaves += leafCount[child];
            place.aggregation = std::max(place.aggregation, placements[child].aggregation + 1);
        }
        // A retained subdivision uses its previous proportions. New children
        // still subdivide their own parent using their actual subtree sizes.
        const auto retained = graph.layoutLeafCounts.find(vertex);
        const auto allocationLeaves = retained == graph.layoutLeafCounts.end() ? leaves : retained->second;
        weight[vertex] = std::sqrt(static_cast<double>(allocationLeaves));
        place.radius = 0.19 * (static_cast<double>(place.aggregation) + 1.0);
    }

    placements[graph.root].volume = {{-80.0, -28.0, -30.0}, {80.0, 28.0, 30.0}};
    for (const auto vertex : traversal) {
        auto& place = placements[vertex];
        place.position = place.volume.Center();
        auto children = graph.At(vertex).children;
        if (children.empty()) continue;
        std::ranges::sort(children, [&](Vertex left, Vertex right) {
            const auto& a = graph.At(left);
            const auto& b = graph.At(right);
            return std::tie(a.group, a.id) < std::tie(b.group, b.id);
        });
        auto childRegion = place.volume;
        const auto axis = vertex == graph.root ? 1 : LongestAxis(place.volume);
        const auto margin = place.volume.Extent()[axis] * 0.14;
        childRegion.high[axis] -= margin;
        place.position[axis] = place.volume.high[axis] - margin * 0.43;
        // An annotation uses the reserved margin without moving the existing children.
        std::vector<Vertex> annotations, secondaryAnnotations;
        if (reservedPrefab || !graph.layoutAnnotationLeaves.empty()) {
            std::erase_if(children, [&](Vertex child) {
                if (!isAnnotation(child)) return false;
                auto& region = graph.layoutSecondaryAnnotations.contains(child) ? secondaryAnnotations : annotations;
                region.push_back(child);
                return true;
            });
        }
        Subdivide(children, weight, childRegion, placements);
        if (!annotations.empty()) {
            auto annotationRegion = place.volume;
            annotationRegion.low[axis] = childRegion.high[axis];
            annotationRegion.high[axis] = place.position[axis] - margin * 0.1;
            Subdivide(annotations, weight, annotationRegion, placements);
        }
        if (!secondaryAnnotations.empty()) {
            auto annotationRegion = place.volume;
            annotationRegion.low[axis] = place.position[axis] + margin * 0.1;
            Subdivide(secondaryAnnotations, weight, annotationRegion, placements);
        }
    }
    return placements;
}

void ValidateLayout(const Graph& graph, const std::vector<Placement>& layout) {
    if (layout.size() != graph.nodes.size()) throw std::runtime_error("Layout coverage mismatch");
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        const auto& place = layout[vertex];
        const auto& node = graph.At(vertex);
        if (!pixie::IsFinite3D(place.position) || !Contains(place.volume, place.position) ||
            glm::any(glm::lessThanEqual(place.volume.Extent(), pxVec3(0.0))) ||
            !(place.radius > 0.0)) {
            throw std::runtime_error("Invalid placement for " + node.id);
        }
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            const auto& child = layout[node.children[i]];
            if (!Contains(place.volume, child.volume.low) || !Contains(place.volume, child.volume.high) ||
                child.radius >= place.radius) {
                throw std::runtime_error("Invalid child containment or proportion for " + node.id);
            }
            for (std::size_t j = i + 1; j < node.children.size(); ++j) {
                if (Overlaps(child.volume, layout[node.children[j]].volume)) {
                    throw std::runtime_error("Overlapping sibling volumes for " + node.id);
                }
            }
        }
    }
}

std::optional<Vertex> Pick(const std::vector<Placement>& layout, const pixie::Ray3D& ray,
                           std::span<const Vertex> representatives) {
    double nearest = std::numeric_limits<double>::infinity();
    std::optional<Vertex> result;
    for (Vertex vertex = 0; vertex < layout.size(); ++vertex) {
        if (!representatives.empty() && representatives[vertex] != vertex) continue;
        const auto& place = layout[vertex];
        const auto offset = ray.origin - place.position;
        const auto half = glm::dot(offset, ray.direction);
        const auto discriminant = half * half - (glm::dot(offset, offset) - place.radius * place.radius);
        if (discriminant < 0.0) continue;
        const auto near = -half - std::sqrt(discriminant);
        const auto distance = near >= 0.0 ? near : -half + std::sqrt(discriminant);
        if (distance >= 0.0 && distance < nearest) {
            nearest = distance;
            result = vertex;
        }
    }
    return result;
}
}  // namespace explorer
