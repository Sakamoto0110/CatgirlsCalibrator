#pragma once

#include "ManualLinks.hpp"
#include "Semantic.hpp"

namespace explorer {
enum class LinkFilter { Both, Imported, Authored };
enum class DirectionFilter { Any, Directed, Undirected };
enum class IntensityFilter { Any, Unscored, Low, High };

struct RelationQuery {
    LinkFilter origin = LinkFilter::Both;
    DirectionFilter direction = DirectionFilter::Any;
    IntensityFilter intensity = IntensityFilter::Any;
    std::string type, contentClass;
    std::size_t region = NoItem, depth = 0;
};

struct VisibleRelation {
    Vertex from, to;
    std::string_view type;
    bool authored, directed;
    std::optional<double> intensity;
    bool operator==(const VisibleRelation&) const = default;
};
struct Neighborhood {
    std::vector<VisibleRelation> edges;
    std::vector<Vertex> vertices;
    bool truncated = false;
};

bool Includes(const SemanticMap& map, const RelationQuery& query, const VisibleRelation& edge);
VisibleRelation Imported(const Edge& edge);
Neighborhood Explore(const Graph& graph, const SemanticMap& map, const LinkOverlay& overlay,
                     Vertex origin, const RelationQuery& query, std::size_t budget);
}  // namespace explorer
