#pragma once

#include "Layout.hpp"

#include <array>
#include <cstdint>
#include <map>

namespace explorer {
class SceneHierarchy;

enum class AnchorPole : std::uint8_t { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };
inline constexpr std::size_t AnchorPoleCount = 6;
struct AnchorRef {
    Vertex source;
    AnchorPole pole;
    bool operator==(const AnchorRef&) const = default;
};
struct AnchorPoint {
    AnchorRef ref;
    pxVec3 position;
    std::size_t connections = 0;
};
struct AnchorRoute {
    AnchorRef exit, entry;
    std::size_t ownerCrossings, thirdCrossings;
    bool operator==(const AnchorRoute&) const = default;
};
struct AnchorUsage {
    std::size_t routes = 0, ownerCrossings = 0, thirdCrossings = 0;
};

// The scene owns the placement storage. Refresh before preparing relation
// batches after a layout or visibility change. Resolve takes the surviving
// endpoints of an already filtered, folded relation.
class AnchorRouting {
public:
    AnchorRouting(const Graph& graph, std::span<const Placement> layout);
    bool Refresh(const SceneHierarchy& hierarchy);
    bool BetweenSources(Vertex from, Vertex to) const;
    std::optional<AnchorRoute> Resolve(Vertex from, Vertex to) const;
    const AnchorPoint& Point(AnchorRef ref) const;
    // Six consecutive world-space poles per root child, in source order.
    std::span<const AnchorPoint> Points() const { return points_; }

    void BeginUsage();
    void Count(Vertex from, Vertex to);
    void Count(const AnchorRoute& route);
    const AnchorUsage& Usage() const { return usage_; }
    std::size_t UsageRevision() const { return usageRevision_; }
    std::size_t CacheBytes() const;

    static std::string_view Name(AnchorPole pole);

private:
    struct Group {
        Vertex source;
        ClusterSphere sphere;
        bool visible = false;
    };
    struct Candidate {
        AnchorPole exit, entry;
        double distance;
    };
    struct Corridor {
        std::pair<std::size_t, std::size_t> crossings;
        std::vector<Candidate> candidates;
    };

    Corridor BuildCorridor(std::size_t first, std::size_t second) const;
    std::size_t PointIndex(AnchorRef ref) const;

    std::span<const Placement> layout_;
    std::vector<Group> groups_;
    std::vector<std::size_t> groupOf_;
    std::vector<AnchorPoint> points_;
    mutable std::map<std::pair<std::size_t, std::size_t>, Corridor> corridors_;
    AnchorUsage usage_;
    std::size_t usageRevision_ = 0;
};
}  // namespace explorer
