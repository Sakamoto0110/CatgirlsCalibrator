#include "SemanticRegions.hpp"
#include "SceneGeometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace explorer {
namespace {
pxVec3f BranchColor(pxVec3f family, std::size_t source, std::size_t sibling) {
    constexpr std::array<pxVec3f, 4> cooler{{
        {0.24f, 0.63f, 0.95f}, {0.98f, 0.65f, 0.25f}, {0.40f, 0.50f, 0.96f}, {0.35f, 0.78f, 0.66f}
    }};
    constexpr std::array<pxVec3f, 4> warmer{{
        {0.32f, 0.86f, 0.54f}, {0.88f, 0.34f, 0.31f}, {0.76f, 0.41f, 0.83f}, {0.62f, 0.81f, 0.42f}
    }};
    const auto cool = glm::mix(family, cooler[source % cooler.size()], 0.48f);
    const auto warm = glm::mix(family, warmer[source % warmer.size()], 0.48f);
    constexpr std::array<float, 8> shades{0.00f, 0.80f, 0.38f, 1.00f, 0.19f, 0.62f, 0.92f, 0.49f};
    const auto shade = sibling % shades.size();
    return glm::mix(cool, warm, shades[shade]) * (shade % 2 == 0 ? 0.90f : 1.08f);
}

float Reveal(double radius, std::size_t depth) {
    const auto start = depth == 2 ? 23.0 : 33.0;
    const auto end = depth == 2 ? 47.0 : 65.0;
    const auto t = std::clamp((radius - start) / (end - start), 0.0, 1.0);
    return static_cast<float>(t * t * (3.0 - 2.0 * t));
}

void Contour(std::vector<EdgeSegment>& strokes, const ClusterSphere& sphere, pxVec3 eye,
             pxVec3f tint, std::size_t depth, float opacity) {
    const auto towardEye = eye - sphere.center;
    const auto distance = glm::length(towardEye);
    if (distance <= sphere.radius) return;

    // The circle of tangent points gives the sphere's silhouette in perspective.
    const auto normal = towardEye / distance;
    const auto ratio = sphere.radius / distance;
    const auto center = sphere.center + normal * (ratio * sphere.radius);
    const auto radius = sphere.radius * std::sqrt(1.0 - ratio * ratio);
    const auto up = std::abs(normal.y) < 0.9 ? pxVec3(0, 1, 0) : pxVec3(1, 0, 0);
    const auto right = glm::normalize(glm::cross(up, normal)) * radius;
    const auto vertical = glm::cross(normal, right);
    const EdgeStyle style{{glm::mix(tint, pxVec3f(0.67f, 0.73f, 0.81f), 0.24f), depth == 1 ? 1.1f : 0.85f},
                          {opacity * (depth == 1 ? 0.50f : 0.38f), 0.0f, 0.0f, 0.0f}};
    constexpr int Steps = 96;
    auto previous = pxVec3f(center + right);
    for (int i = 1; i <= Steps; ++i) {
        const auto angle = 2.0 * std::numbers::pi * i / Steps;
        const auto point = pxVec3f(center + std::cos(angle) * right + std::sin(angle) * vertical);
        strokes.push_back({previous, point, style});
        previous = point;
    }
}
}

SemanticRegions::SemanticRegions(const Graph& graph) : graph_(graph), colors_(graph.nodes.size()) {
    colors_[graph.root] = {0.65f, 0.76f, 0.87f};
    const auto& sources = graph.At(graph.root).children;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto source = sources[i];
        const auto family = SourceColor(i);
        const auto& sourceNode = graph.At(source);
        colors_[source] = family;
        if (!sourceNode.children.empty()) branches_.push_back(source);
        auto subregions = sourceNode.children;
        std::ranges::sort(subregions, {}, [&](Vertex vertex) -> const std::string& { return graph.At(vertex).id; });
        for (std::size_t subgroup = 0; subgroup < subregions.size(); ++subgroup) {
            const auto branch = subregions[subgroup];
            const auto tint = BranchColor(family, i, subgroup);
            colors_[branch] = tint;
            auto children = graph.At(branch).children;
            std::ranges::sort(children, {}, [&](Vertex vertex) -> const std::string& { return graph.At(vertex).id; });
            for (std::size_t child = 0; child < children.size(); ++child) {
                colors_[children[child]] = graph.At(children[child]).children.size() > 1
                    ? glm::mix(tint, BranchColor(family, i, child), 0.36f) : tint;
            }
            std::vector<Vertex> pending{branch};
            while (!pending.empty()) {
                const auto vertex = pending.back();
                pending.pop_back();
                const auto& node = graph.At(vertex);
                if (!node.children.empty() && (node.depth == 2 || (node.depth == 3 && node.children.size() > 1)))
                    branches_.push_back(vertex);
                if (vertex != branch)
                    for (const auto child : node.children) colors_[child] = colors_[vertex];
                pending.insert(pending.end(), node.children.rbegin(), node.children.rend());
            }
        }
    }
}

void SemanticRegions::Update(const Navigation& navigation, const SceneHierarchy& hierarchy,
                             std::span<const Placement> layout) {
    const auto& camera = navigation.Camera();
    const auto viewport = camera.Viewport();
    const auto pose = navigation.Pose();
    if (pose_ == pose && fov_ == navigation.VerticalFov() && viewport_.width == viewport.width &&
        viewport_.height == viewport.height) return;
    pose_ = pose;
    viewport_ = viewport;
    fov_ = navigation.VerticalFov();

    labels_.clear();
    strokes_.clear();
    const auto view = camera.MakeView();
    const auto focal = 0.5 * viewport.height * view.ProjectionMatrix()[1][1];
    for (const auto vertex : branches_) {
        if (!hierarchy.Visible(vertex)) continue;
        const auto& sphere = layout[vertex].cluster;
        const auto level = graph_.At(vertex).depth;
        const auto z = -(view.ViewMatrix() * glm::dvec4(sphere.center, 1.0)).z;
        if (sphere.radius <= 0.0 || z + sphere.radius <= 0.0) continue;

        // Use center-plane size for stable disclosure near the camera.
        const auto radius = focal * sphere.radius / std::max(z, sphere.radius);
        if (level == 1) {
            if (!hierarchy.Collapsed(vertex))
                Contour(strokes_, sphere, camera.Position(), colors_[vertex], level, 1.0f);
            continue;
        }
        const auto opacity = Reveal(radius, level);
        if (opacity <= 0.0f) continue;
        const auto center = camera.WorldToScreen(sphere.center);
        if (!center || center->depth < 0.0 || center->depth > 1.0) continue;
        const auto [x, y] = center->pixel;
        if (x + radius < 0 || x - radius > viewport.width ||
            y + radius < GraphHeaderHeight || y - radius > viewport.height - GraphFooterHeight) continue;
        labels_.push_back({vertex, center->pixel, radius, opacity});
    }

    // Broad regions get first claim on nearby screen space. At the same level,
    // favor nearer regions and use the graph vertex for a deterministic tie.
    std::ranges::sort(labels_, [&](const ProjectedRegion& a, const ProjectedRegion& b) {
        const auto depthA = graph_.At(a.vertex).depth, depthB = graph_.At(b.vertex).depth;
        if (depthA != depthB) return depthA < depthB;
        if (a.radius != b.radius) return a.radius > b.radius;
        return a.vertex < b.vertex;
    });
    std::array<int, 4> contoursPerDepth{};
    for (const auto& label : labels_) {
        const auto level = graph_.At(label.vertex).depth;
        if (contoursPerDepth[level] >= 16 || hierarchy.Collapsed(label.vertex)) continue;
        Contour(strokes_, layout[label.vertex].cluster, camera.Position(), colors_[label.vertex], level, label.opacity);
        ++contoursPerDepth[level];
    }
    contours_.Upload(strokes_);

    // Large foreground markers can completely hide a branch at close range.
    // Cull its badge when a foreign marker covers the center well inside its rim.
    struct Occluder {
        Vertex vertex;
        pxVec3 offset;
        double surface;
    };
    std::vector<Occluder> occluders;
    if (labels_.empty()) return;
    constexpr double MinimumCoverPixels = 25.0;
    const auto eye = camera.Position();
    for (Vertex vertex = 0; vertex < layout.size(); ++vertex) {
        const auto& place = layout[vertex];
        const auto offset = place.position - eye;
        const auto distanceSquared = glm::dot(offset, offset);
        const auto cover = focal * place.radius;
        if (cover * cover < MinimumCoverPixels * MinimumCoverPixels * distanceSquared ||
            !hierarchy.Visible(vertex)) continue;
        occluders.push_back({vertex, offset, distanceSquared - place.radius * place.radius * 0.62});
    }
    std::erase_if(labels_, [&](const ProjectedRegion& label) {
        const auto offset = layout[label.vertex].cluster.center - eye;
        const auto distance = glm::length(offset);
        if (distance <= 0.0) return true;
        const auto ray = offset / distance;
        return std::ranges::any_of(occluders, [&](const Occluder& marker) {
            const auto along = glm::dot(ray, marker.offset);
            const auto discriminant = along * along - marker.surface;
            if (discriminant <= 0.0) return false;
            const auto root = std::sqrt(discriminant);
            const auto near = along - root;
            const auto hit = near >= 0.0 ? near : along + root;
            if (hit < 0.0 || hit >= distance) return false;
            auto ancestor = marker.vertex;
            while (graph_.At(ancestor).depth > graph_.At(label.vertex).depth)
                ancestor = *graph_.At(ancestor).parent;
            return ancestor != label.vertex;
        });
    });
}
}  // namespace explorer
