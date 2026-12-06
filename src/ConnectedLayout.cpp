#include "Layout.hpp"
#include "Navigation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <tuple>

namespace explorer {
namespace {
constexpr double MarkerGap = 0.12;
constexpr double EnvelopePadding = 0.04;
constexpr std::size_t DirectionCount = 48;

std::array<pxVec3, DirectionCount> Directions(std::string_view id) {
    std::uint32_t hash = 2166136261u;
    for (const auto ch : id) hash = (hash ^ static_cast<unsigned char>(ch)) * 16777619u;
    const auto phase = 2.0 * std::numbers::pi * hash / 4294967296.0;
    const auto tilt = std::sin(phase) * 0.9;
    const auto sine = std::sin(tilt), cosine = std::cos(tilt);
    constexpr auto goldenAngle = std::numbers::pi * (3.0 - 2.23606797749979);
    std::array<pxVec3, DirectionCount> result;
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto y = 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / result.size();
        const auto ring = std::sqrt(1.0 - y * y);
        const auto x = ring * std::cos(phase + goldenAngle * i);
        const auto z = ring * std::sin(phase + goldenAngle * i);
        result[i] = {x, cosine * y - sine * z, sine * y + cosine * z};
    }
    return result;
}

Box Enclose(const Box& a, const Box& b) {
    return {glm::min(a.low, b.low), glm::max(a.high, b.high)};
}

ClusterSphere Merge(ClusterSphere a, const ClusterSphere& b) {
    const auto delta = b.center - a.center;
    const auto distance = glm::length(delta);
    if (distance + b.radius <= a.radius) return a;
    if (distance + a.radius <= b.radius) return b;
    const auto radius = (distance + a.radius + b.radius) * 0.5;
    a.center += delta * ((radius - a.radius) / distance);
    a.radius = radius;
    return a;
}

ClusterSphere Envelope(std::span<const ClusterSphere> spheres) {
    auto bounds = spheres.front().Bounds();
    auto merged = spheres.front();
    for (const auto& sphere : spheres.subspan(1)) {
        bounds = Enclose(bounds, sphere.Bounds());
        merged = Merge(merged, sphere);
    }
    // A box center or an incremental enclosing sphere may be tighter.
    auto best = merged;
    for (const auto center : {bounds.Center(), spheres.front().center}) {
        double radius = 0.0;
        for (const auto& sphere : spheres)
            radius = std::max(radius, glm::distance(center, sphere.center) + sphere.radius);
        if (radius < best.radius) best = {center, radius};
    }
    best.radius += EnvelopePadding;
    return best;
}

struct PackedBranch {
    pxVec3 markerOffset{0.0};
    double radius = 0.0;
};

void PackChildren(const Graph& graph, Vertex vertex, double markerRadius,
                  std::span<PackedBranch> branches, std::span<pxVec3> offsets) {
    auto children = graph.At(vertex).children;
    if (children.empty()) {
        branches[vertex] = {pxVec3(0.0), markerRadius + EnvelopePadding};
        return;
    }
    std::ranges::sort(children, [&](Vertex a, Vertex b) {
        if (branches[a].radius != branches[b].radius) return branches[a].radius > branches[b].radius;
        return graph.At(a).id < graph.At(b).id;
    });
    const auto directions = Directions(graph.At(vertex).id);
    std::vector<ClusterSphere> occupants{{pxVec3(0.0), markerRadius}};
    std::vector<std::pair<double, double>> intervals;
    intervals.reserve(children.size());
    occupants.reserve(children.size() + 1);
    for (const auto child : children) {
        const auto radius = branches[child].radius;
        auto nearest = std::numeric_limits<double>::infinity();
        pxVec3 position{0.0};
        // A ray may pass through a void between occupied spheres. Use its
        // first available interval so later branches also fill the interior.
        for (const auto direction : directions) {
            intervals.clear();
            for (const auto& prior : occupants) {
                const auto along = glm::dot(prior.center, direction);
                const auto separation = prior.radius + radius + MarkerGap;
                if (along + separation <= 0.0 || along - separation >= nearest) continue;
                const auto discriminant = separation * separation -
                    (glm::dot(prior.center, prior.center) - along * along);
                if (discriminant <= 0.0) continue;
                const auto reach = std::sqrt(discriminant);
                intervals.emplace_back(along - reach, along + reach);
            }
            std::ranges::sort(intervals);
            double distance = 0.0;
            for (const auto& [entry, exit] : intervals) {
                if (entry > distance) break;
                distance = std::max(distance, exit);
            }
            if (distance < nearest) {
                nearest = distance;
                position = direction * distance;
            }
        }
        offsets[child] = position;
        occupants.push_back({position, radius});
    }
    const auto enclosing = Envelope(occupants);
    branches[vertex] = {-enclosing.center, enclosing.radius};
    for (const auto child : children) offsets[child] -= enclosing.center;
}

using Connections = std::map<Vertex, std::size_t>;

struct Rotation {
    pxVec3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    pxVec3 Apply(pxVec3 point) const { return point.x * x + point.y * y + point.z * z; }
};

Rotation Orient(std::span<const Vertex> children, pxVec3 center, std::span<const pxVec3> offsets,
                std::span<const Connections> weights, std::span<const pxVec3> sourceCenters) {
    double best = 0.0;
    Rotation result;
    std::vector<std::pair<pxVec3, pxVec3>> preferences;
    for (const auto child : children) {
        if (weights[child].empty() || glm::dot(offsets[child], offsets[child]) == 0.0) continue;
        pxVec3 wanted{0.0};
        for (const auto [source, count] : weights[child]) {
            const auto direction = sourceCenters[source] - center;
            if (glm::dot(direction, direction) > 0.0)
                wanted += glm::normalize(direction) * static_cast<double>(count);
        }
        preferences.emplace_back(glm::normalize(offsets[child]), wanted);
    }
    if (preferences.empty()) return result;
    constexpr std::array<pxVec3, 6> axes{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1},
                                          {-1, 0, 0}, {0, -1, 0}, {0, 0, -1}}};
    best = -std::numeric_limits<double>::infinity();
    for (const auto x : axes) {
        for (const auto y : axes) {
            if (glm::dot(x, y) != 0.0) continue;
            const Rotation candidate{x, y, glm::cross(x, y)};
            double score = 0.0;
            for (const auto& [local, wanted] : preferences) score += glm::dot(candidate.Apply(local), wanted);
            if (score > best) {
                best = score;
                result = candidate;
            }
        }
    }
    return result;
}

std::pair<double, double> HorizontalSilhouette(const Navigation& navigation, const ClusterSphere& sphere) {
    const auto& camera = navigation.Camera();
    const auto forward = glm::normalize(navigation.Pose().target - camera.Position());
    const auto right = glm::normalize(glm::cross(forward, pxVec3(0, 1, 0)));
    const auto local = sphere.center - camera.Position();
    const auto depth = glm::dot(local, forward), x = glm::dot(local, right);
    const auto denominator = depth * depth - sphere.radius * sphere.radius;
    const auto edge = sphere.radius * std::sqrt(x * x + denominator);
    return {(x * depth - edge) / denominator, (x * depth + edge) / denominator};
}

bool PassesThrough(pxVec3 from, pxVec3 to, const ClusterSphere& sphere) {
    const auto direction = to - from;
    const auto lengthSquared = glm::dot(direction, direction);
    const auto time = lengthSquared == 0.0 ? 0.0 :
        std::clamp(glm::dot(sphere.center - from, direction) / lengthSquared, 0.0, 1.0);
    const auto delta = from + time * direction - sphere.center;
    return glm::dot(delta, delta) < sphere.radius * sphere.radius;
}

void CenterMarker(const Graph& graph, Vertex vertex, std::span<Placement> placements) {
    auto& place = placements[vertex];
    const auto start = place.position - place.cluster.center;
    const auto distance = glm::length(start);
    if (distance <= 0.1 * place.cluster.radius || graph.At(vertex).children.empty()) return;

    // Sibling envelopes are disjoint. Only ancestors and descendants can
    // occupy space inside this envelope.
    auto occupants = graph.At(vertex).children;
    for (std::size_t i = 0; i < occupants.size(); ++i) {
        const auto& children = graph.At(occupants[i]).children;
        occupants.insert(occupants.end(), children.begin(), children.end());
    }
    for (auto parent = graph.At(vertex).parent; parent; parent = graph.At(*parent).parent)
        occupants.push_back(*parent);

    auto best = distance;
    const auto tryOffset = [&](pxVec3 offset) {
        const auto length = glm::length(offset);
        if (length >= best || length + place.radius > place.cluster.radius) return;
        const auto position = place.cluster.center + offset;
        for (const auto other : occupants) {
            const auto delta = position - placements[other].position;
            const auto clearance = place.radius + placements[other].radius + MarkerGap * 0.5;
            if (glm::dot(delta, delta) < clearance * clearance) return;
        }
        best = length;
        place.position = position;
    };
    for (const auto fraction : {0.0, 0.25, 0.5, 0.75}) tryOffset(start * fraction);
    const auto directions = Directions(graph.At(vertex).id);
    for (const auto fraction : {0.2, 0.4, 0.6}) {
        if (distance * fraction >= best) break;
        for (std::size_t i = 0; i < directions.size(); i += 3)
            tryOffset(directions[i] * (distance * fraction));
    }
}

void RoundSource(const Graph& graph, Vertex source, std::span<const Vertex> order,
                 std::span<const Vertex> sourceOf, std::span<Placement> placements) {
    std::vector<Vertex> branch;
    pxVec3 mean{0.0};
    for (const auto vertex : order) {
        if (sourceOf[vertex] != source) continue;
        branch.push_back(vertex);
        mean += placements[vertex].position;
    }
    mean /= static_cast<double>(branch.size());
    glm::dmat3 moment(0.0);
    for (const auto vertex : branch) {
        const auto delta = placements[vertex].position - mean;
        moment += glm::outerProduct(delta, delta);
    }

    // Rotate the second moments into their principal axes. Only widen short
    // axes, so this adjustment cannot reduce any marker-to-marker distance.
    glm::dmat3 frame(1.0);
    for (int iteration = 0; iteration < 10; ++iteration) {
        int a = 0, b = 1;
        for (const auto& [i, j] : {std::pair{0, 2}, std::pair{1, 2}}) {
            if (std::abs(moment[i][j]) > std::abs(moment[a][b])) {
                a = i;
                b = j;
            }
        }
        if (std::abs(moment[a][b]) < 1e-9) break;
        const auto angle = 0.5 * std::atan2(2.0 * moment[a][b], moment[b][b] - moment[a][a]);
        glm::dmat3 rotation(1.0);
        rotation[a][a] = rotation[b][b] = std::cos(angle);
        rotation[a][b] = -std::sin(angle);
        rotation[b][a] = std::sin(angle);
        moment = glm::transpose(rotation) * moment * rotation;
        frame *= rotation;
    }
    const auto goal = 0.62 * std::max({moment[0][0], moment[1][1], moment[2][2]});
    if (goal <= 0.0) return;
    pxVec3 factor{1.0};
    for (int axis = 0; axis < 3; ++axis) {
        const auto variance = std::max(moment[axis][axis], goal / (2.15 * 2.15));
        factor[axis] = std::max(1.0, std::sqrt(goal / variance));
    }
    if (factor == pxVec3(1.0)) return;
    for (const auto vertex : branch) {
        auto& position = placements[vertex].position;
        position = mean + frame * (factor * (glm::transpose(frame) * (position - mean)));
    }
    // Refit the envelopes around the shaped branches. Sibling envelopes can
    // share empty space, while their actual markers keep their clearance.
    std::vector<ClusterSphere> bounds;
    for (auto it = branch.rbegin(); it != branch.rend(); ++it) {
        auto& place = placements[*it];
        bounds.assign(1, {place.position, place.radius});
        for (const auto child : graph.At(*it).children) bounds.push_back(placements[child].cluster);
        place.cluster = Envelope(bounds);
        place.volume = place.cluster.Bounds();
    }
}
}

std::vector<Placement> ArrangeConnected(const Graph& graph, pixie::FramebufferSize viewport,
                                        int topInset, int bottomInset) {
    auto placements = Arrange(graph);
    const auto& sources = graph.At(graph.root).children;
    std::vector<Vertex> sourceOf(graph.nodes.size(), graph.root);
    std::vector<Vertex> order{graph.root};
    order.reserve(graph.nodes.size());
    for (std::size_t index = 0; index < order.size(); ++index) {
        const auto vertex = order[index];
        for (const auto child : graph.At(vertex).children) {
            sourceOf[child] = vertex == graph.root ? child : sourceOf[vertex];
            order.push_back(child);
        }
    }

    std::vector<Connections> weights(graph.nodes.size());
    std::vector<const Edge*> crossSource;
    for (const auto& edge : graph.edges) {
        const auto from = sourceOf[edge.from], to = sourceOf[edge.to];
        if (edge.type == "contains" || from == to || from == graph.root || to == graph.root) continue;
        ++weights[edge.from][to];
        ++weights[edge.to][from];
        crossSource.push_back(&edge);
    }

    const auto source = [&](std::string_view id) -> std::optional<Vertex> {
        const auto found = std::ranges::find(sources, id, [&](Vertex vertex) -> std::string_view { return graph.At(vertex).id; });
        if (found == sources.end()) return {};
        return *found;
    };
    const auto prefabs = source("prefabs#"), catalog = source("catalog#"), outfits = source("outfits#"),
               scene = source("scene25#");
    const bool familiar = prefabs && catalog && outfits && sources.size() == (scene ? 4 : 3);

    std::vector<PackedBranch> branches(graph.nodes.size());
    std::vector<pxVec3> offsets(graph.nodes.size(), pxVec3(0.0));
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const auto vertex = *it;
        const auto& node = graph.At(vertex);
        if (vertex == graph.root && familiar) continue;
        PackChildren(graph, vertex, placements[vertex].radius, branches, offsets);
        if (node.parent && *node.parent != graph.root)
            for (const auto [destination, count] : weights[vertex]) weights[*node.parent][destination] += count;
    }

    const auto place = [&](Vertex vertex, pxVec3 center, const Rotation& rotation) {
        auto& entry = placements[vertex];
        entry.cluster = {center, branches[vertex].radius};
        entry.position = center + rotation.Apply(branches[vertex].markerOffset);
        entry.volume = entry.cluster.Bounds();
    };
    std::vector<pxVec3> centers(graph.nodes.size(), pxVec3(0.0));
    const auto layOut = [&] {
        for (const auto vertex : order) {
            if (vertex == graph.root && familiar) continue;
            const auto& children = graph.At(vertex).children;
            const auto rotation = Orient(children, centers[vertex], offsets, weights, centers);
            place(vertex, centers[vertex], rotation);
            for (const auto child : children) centers[child] = centers[vertex] + rotation.Apply(offsets[child]);
        }
        for (const auto vertex : order)
            if (vertex != graph.root || !familiar) CenterMarker(graph, vertex, placements);
    };

    if (!familiar) {
        layOut();
        return placements;
    }

    const auto size = [&](Vertex vertex) { return branches[vertex].radius; };
    auto upper = std::max(size(*catalog), size(*prefabs));
    auto& root = placements[graph.root];
    root.position = pxVec3(0.0);
    const auto placeSources = [&](double gap) {
        centers[*prefabs] = {-gap * 0.5 - size(*prefabs), 0, 0};
        centers[*catalog] = {gap * 0.5 + size(*catalog), 0, 0};
        centers[*outfits] = {0, -upper - size(*outfits) - gap * 0.45, 0};
        if (scene) centers[*scene] = {0, upper + size(*scene) + gap * 0.4, 0};
        root.volume = {pxVec3(-root.radius), pxVec3(root.radius)};
        root.cluster = {root.position, root.radius};
        for (const auto vertex : sources) {
            const ClusterSphere sphere{centers[vertex], size(vertex)};
            root.volume = Enclose(root.volume, sphere.Bounds());
        }
        if (viewport.width > 0 && viewport.height > 0) {
            Navigation navigation(root.volume, topInset, bottomInset);
            navigation.Update(viewport);
            const auto left = HorizontalSilhouette(navigation, {centers[*prefabs], size(*prefabs)});
            const auto right = HorizontalSilhouette(navigation, {centers[*catalog], size(*catalog)});
            const auto target = std::midpoint(left.second, right.first);
            // Solve within the existing bounds so the alignment keeps the
            // overview lens and the rest of the source placement.
            auto low = std::max(root.volume.low.x + size(*outfits), -gap * 0.2);
            auto high = std::min(root.volume.high.x - size(*outfits), gap * 0.2);
            for (int step = 0; step < 24; ++step) {
                centers[*outfits].x = std::midpoint(low, high);
                const auto span = HorizontalSilhouette(navigation, {centers[*outfits], size(*outfits)});
                if (std::midpoint(span.first, span.second) < target) low = centers[*outfits].x;
                else high = centers[*outfits].x;
            }
        }
        for (const auto vertex : sources)
            root.cluster.radius = std::max(root.cluster.radius, glm::length(centers[vertex]) + size(vertex));
    };

    placeSources(std::max(2.0 * root.radius + MarkerGap, 0.25 * upper));
    layOut();
    for (const auto vertex : sources) RoundSource(graph, vertex, order, sourceOf, placements);
    const auto local = placements;
    for (const auto vertex : sources) branches[vertex].radius = local[vertex].cluster.radius;
    upper = std::max(size(*catalog), size(*prefabs));
    const auto middle = std::max(size(*outfits), scene ? size(*scene) : 0.0);

    // Use the tighter footprint where the real links clear the other
    // envelopes. The final attempt leaves a full vertical corridor.
    const auto initialGap = std::max(2.0 * root.radius + MarkerGap, 0.25 * upper);
    for (int attempt = 0; attempt < 6; ++attempt) {
        const auto gap = attempt < 5 ? initialGap + attempt * 0.18 * middle : 3.5 * middle + initialGap;
        placeSources(gap);
        for (const auto vertex : order) {
            if (vertex == graph.root) continue;
            const auto sourceRoot = sourceOf[vertex];
            const auto translation = centers[sourceRoot] - local[sourceRoot].cluster.center;
            auto& place = placements[vertex];
            place.cluster = {local[vertex].cluster.center + translation, local[vertex].cluster.radius};
            place.position = local[vertex].position + translation;
            place.volume = place.cluster.Bounds();
        }
        const auto clear = std::ranges::none_of(crossSource, [&](const Edge* edge) {
            return std::ranges::any_of(sources, [&](Vertex vertex) {
                return vertex != sourceOf[edge->from] && vertex != sourceOf[edge->to] &&
                    PassesThrough(placements[edge->from].position, placements[edge->to].position,
                                  placements[vertex].cluster);
            });
        });
        if (clear) break;
    }
    return placements;
}
}  // namespace explorer
