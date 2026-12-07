#include "AnchorRouting.hpp"
#include "Semantic.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace explorer {
namespace {
const std::array<pxVec3, AnchorPoleCount> Directions{{
    {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}
}};
constexpr std::array<std::string_view, AnchorPoleCount> Names{"+X", "-X", "+Y", "-Y", "+Z", "-Z"};

bool Crosses(const ClusterSphere& sphere, pxVec3 from, pxVec3 segment, double lengthSquared) {
    const auto offset = sphere.center - from;
    const auto t = std::clamp(glm::dot(offset, segment) / lengthSquared, 0.0, 1.0);
    const auto closest = offset - t * segment;
    const auto radiusSquared = sphere.radius * sphere.radius;
    return glm::dot(closest, closest) < radiusSquared * (1.0 - 1e-12);
}
}  // namespace

AnchorRouting::AnchorRouting(const Graph& graph, std::span<const Placement> layout)
    : layout_(layout), groupOf_(layout.size(), NoItem) {
    for (const auto source : graph.At(graph.root).children) {
        const auto group = groups_.size();
        groups_.push_back({source});
        for (std::size_t i = 0; i < Directions.size(); ++i)
            points_.push_back({{source, static_cast<AnchorPole>(i)}, pxVec3(0.0)});
        std::vector<Vertex> descendants{source};
        for (std::size_t i = 0; i < descendants.size(); ++i) {
            const auto vertex = descendants[i];
            groupOf_[vertex] = group;
            const auto& children = graph.At(vertex).children;
            descendants.insert(descendants.end(), children.begin(), children.end());
        }
    }
    Refresh(SceneHierarchy{});
}

bool AnchorRouting::Refresh(const SceneHierarchy& hierarchy) {
    bool changed = false;
    for (std::size_t group = 0; group < groups_.size(); ++group) {
        auto& state = groups_[group];
        const auto& sphere = layout_[state.source].cluster;
        const bool visible = sphere.radius > 0.0 && hierarchy.Visible(state.source);
        if (state.visible == visible && state.sphere.center == sphere.center && state.sphere.radius == sphere.radius)
            continue;
        state.sphere = sphere;
        state.visible = visible;
        changed = true;
        for (std::size_t pole = 0; pole < Directions.size(); ++pole)
            points_[group * Directions.size() + pole].position = sphere.center + sphere.radius * Directions[pole];
    }
    // A moving group can block corridors between two other groups.
    if (changed) corridors_.clear();
    return changed;
}

AnchorRouting::Corridor AnchorRouting::BuildCorridor(std::size_t first, std::size_t second) const {
    const auto worst = std::numeric_limits<std::size_t>::max();
    Corridor result{{worst, worst}, {}};
    for (std::size_t exit = 0; exit < Directions.size(); ++exit) {
        for (std::size_t entry = 0; entry < Directions.size(); ++entry) {
            const auto from = points_[first * Directions.size() + exit].position;
            const auto to = points_[second * Directions.size() + entry].position;
            const auto segment = to - from;
            const auto lengthSquared = glm::dot(segment, segment);
            if (lengthSquared <= 0.0) continue;
            constexpr double tolerance = 1e-9;
            const auto owners = std::size_t(glm::dot(segment, Directions[exit]) < -tolerance) +
                std::size_t(glm::dot(-segment, Directions[entry]) < -tolerance);
            if (owners > result.crossings.first) continue;
            std::size_t third = 0;
            for (std::size_t group = 0; group < groups_.size(); ++group) {
                if (group != first && group != second && groups_[group].visible &&
                    Crosses(groups_[group].sphere, from, segment, lengthSquared)) ++third;
            }
            const auto crossings = std::pair{owners, third};
            if (crossings > result.crossings) continue;
            if (crossings < result.crossings) {
                result.crossings = crossings;
                result.candidates.clear();
            }
            result.candidates.push_back({static_cast<AnchorPole>(exit), static_cast<AnchorPole>(entry),
                                         std::sqrt(lengthSquared)});
        }
    }
    return result;
}

std::optional<AnchorRoute> AnchorRouting::Resolve(Vertex from, Vertex to) const {
    auto first = groupOf_[from], second = groupOf_[to];
    if (first == second || first == NoItem || second == NoItem ||
        !groups_[first].visible || !groups_[second].visible) return std::nullopt;
    const bool reversed = first > second;
    if (reversed) {
        std::swap(first, second);
        std::swap(from, to);
    }
    const auto [where, created] = corridors_.try_emplace({first, second});
    auto& corridor = where->second;
    if (created) corridor = BuildCorridor(first, second);

    const Candidate* best = nullptr;
    double distance = std::numeric_limits<double>::infinity();
    const auto a = layout_[from].position, b = layout_[to].position;
    for (const auto& candidate : corridor.candidates) {
        const auto exit = points_[first * Directions.size() + static_cast<std::size_t>(candidate.exit)].position;
        const auto entry = points_[second * Directions.size() + static_cast<std::size_t>(candidate.entry)].position;
        const auto length = glm::length(exit - a) + candidate.distance + glm::length(b - entry);
        if (length < distance - 1e-9) {
            best = &candidate;
            distance = length;
        }
    }
    if (!best) return std::nullopt;
    AnchorRoute route{{groups_[first].source, best->exit}, {groups_[second].source, best->entry},
                      corridor.crossings.first, corridor.crossings.second};
    if (reversed) std::swap(route.exit, route.entry);
    return route;
}

bool AnchorRouting::BetweenSources(Vertex from, Vertex to) const {
    const auto first = groupOf_[from], second = groupOf_[to];
    return first != NoItem && second != NoItem && first != second;
}

std::size_t AnchorRouting::PointIndex(AnchorRef ref) const {
    return groupOf_[ref.source] * Directions.size() + static_cast<std::size_t>(ref.pole);
}

const AnchorPoint& AnchorRouting::Point(AnchorRef ref) const {
    return points_.at(PointIndex(ref));
}

void AnchorRouting::BeginUsage() {
    for (auto& point : points_) point.connections = 0;
    usage_ = {};
    ++usageRevision_;
}

void AnchorRouting::Count(Vertex from, Vertex to) {
    if (const auto route = Resolve(from, to)) Count(*route);
}

void AnchorRouting::Count(const AnchorRoute& route) {
    ++points_[PointIndex(route.exit)].connections;
    ++points_[PointIndex(route.entry)].connections;
    ++usage_.routes;
    usage_.ownerCrossings += route.ownerCrossings != 0;
    usage_.thirdCrossings += route.thirdCrossings != 0;
}

std::size_t AnchorRouting::CacheBytes() const {
    auto bytes = groups_.capacity() * sizeof(Group) + groupOf_.capacity() * sizeof(std::size_t) +
        points_.capacity() * sizeof(AnchorPoint);
    for (const auto& [pair, corridor] : corridors_)
        bytes += sizeof(pair) + sizeof(corridor) + corridor.candidates.capacity() * sizeof(Candidate);
    return bytes;
}

std::string_view AnchorRouting::Name(AnchorPole pole) {
    return Names.at(static_cast<std::size_t>(pole));
}
}  // namespace explorer
