#pragma once

#include "ManualLinks.hpp"
#include "Semantic.hpp"

namespace explorer {
enum class RelationOrigin { Explicit, Derived, Authored, PreferencePreview, PreferenceOverride };
enum class LinkFilter { Both, Imported, Authored, Explicit, Derived, Count };
enum class DirectionFilter { Any, Directed, Undirected };
enum class IntensityFilter { Any, Unscored, Low, High };

struct RelationQuery {
    LinkFilter origin = LinkFilter::Both;
    DirectionFilter direction = DirectionFilter::Any;
    IntensityFilter intensity = IntensityFilter::Any;
    std::string type, contentClass;
    std::size_t region = NoItem, depth = 0;
    bool operator==(const RelationQuery&) const = default;
};

struct VisibleRelation {
    Vertex from, to;
    std::string_view type;
    RelationOrigin origin;
    bool directed;
    std::optional<double> intensity;
    bool operator==(const VisibleRelation&) const = default;
};
struct Neighborhood {
    std::vector<VisibleRelation> edges;
    std::vector<Vertex> vertices;
    bool truncated = false;
};

bool Includes(const SemanticMap& map, const RelationQuery& query, const VisibleRelation& edge);
bool AllowsOrigin(LinkFilter filter, RelationOrigin origin);
std::string_view OriginName(RelationOrigin origin);
VisibleRelation Imported(const Edge& edge);
std::vector<VisibleRelation> IncidentRelations(const Graph& graph, const SemanticMap& map, const LinkOverlay* overlay,
                                               Vertex origin, const RelationQuery& query);
Neighborhood Explore(const Graph& graph, const SemanticMap& map, const LinkOverlay& overlay,
                     Vertex origin, const RelationQuery& query, std::size_t budget);
}  // namespace explorer
