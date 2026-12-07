#include "RelationView.hpp"

#include <algorithm>

namespace explorer {
bool AllowsOrigin(LinkFilter filter, RelationOrigin origin) {
    if (origin == RelationOrigin::PreferencePreview || origin == RelationOrigin::PreferenceOverride) return false;
    switch (filter) {
    case LinkFilter::Both: return true;
    case LinkFilter::Imported: return origin != RelationOrigin::Authored;
    case LinkFilter::Authored: return origin == RelationOrigin::Authored;
    case LinkFilter::Explicit: return origin == RelationOrigin::Explicit;
    case LinkFilter::Derived: return origin == RelationOrigin::Derived;
    default: return false;
    }
}

std::string_view OriginName(RelationOrigin origin) {
    switch (origin) {
    case RelationOrigin::Explicit: return "Explicit";
    case RelationOrigin::Derived: return "Derived";
    case RelationOrigin::Authored: return "Authored";
    case RelationOrigin::PreferencePreview: return "Preview";
    case RelationOrigin::PreferenceOverride: return "Override";
    }
    return {};
}

bool Includes(const SemanticMap& map, const RelationQuery& query, const VisibleRelation& edge) {
    if (!AllowsOrigin(query.origin, edge.origin) ||
        (!query.type.empty() && query.type != edge.type) ||
        (query.direction == DirectionFilter::Directed && !edge.directed) ||
        (query.direction == DirectionFilter::Undirected && edge.directed)) return false;
    if (query.region != NoItem && map.RegionAt(edge.from) != query.region && map.RegionAt(edge.to) != query.region) return false;
    if (!query.contentClass.empty()) {
        const auto matches = [&](Vertex vertex) {
            const auto& tags = map.Tags(vertex);
            return std::ranges::find(tags, query.contentClass) != tags.end();
        };
        if (!matches(edge.from) && !matches(edge.to)) return false;
    }
    switch (query.intensity) {
    case IntensityFilter::Unscored: return !edge.intensity;
    case IntensityFilter::Low: return edge.intensity && *edge.intensity < 0.5;
    case IntensityFilter::High: return edge.intensity && *edge.intensity >= 0.5;
    default: return true;
    }
}

VisibleRelation Imported(const Edge& edge) {
    return {edge.from, edge.to, edge.type, edge.derivation ? RelationOrigin::Derived : RelationOrigin::Explicit,
        edge.directed, std::nullopt};
}

std::vector<VisibleRelation> IncidentRelations(const Graph& graph, const SemanticMap& map, const LinkOverlay* overlay,
                                               Vertex origin, const RelationQuery& query) {
    std::vector<VisibleRelation> result;
    if (origin == NoItem) return result;
    const auto append = [&](const VisibleRelation& edge) {
        if (Includes(map, query, edge)) result.push_back(edge);
    };
    for (const auto index : graph.At(origin).relations) append(Imported(graph.edges[index]));
    if (overlay && AllowsOrigin(query.origin, RelationOrigin::Authored)) {
        for (const auto index : overlay->Incident(origin)) {
            const auto& fields = overlay->Links()[index].fields;
            const auto ends = overlay->Resolve(fields);
            if (ends.from && ends.to) append({*ends.from, *ends.to, RelationName(fields.kind), RelationOrigin::Authored,
                fields.direction == LinkDirection::Directed, fields.intensity});
        }
    }
    return result;
}

Neighborhood Explore(const Graph& graph, const SemanticMap& map, const LinkOverlay& overlay,
                     Vertex origin, const RelationQuery& query, std::size_t budget) {
    Neighborhood result;
    if (!query.depth || origin == NoItem) return result;
    std::vector<std::pair<Vertex, std::size_t>> work{{origin, 0}};
    std::vector<bool> visited(graph.nodes.size()), imported(graph.edges.size()), authored(overlay.Links().size());
    visited.at(origin) = true;
    for (std::size_t cursor = 0; cursor < work.size(); ++cursor) {
        const auto [vertex, depth] = work[cursor];
        if (depth == query.depth) continue;
        const auto append = [&](const VisibleRelation& edge) {
            if (!Includes(map, query, edge)) return true;
            if (result.edges.size() == budget) { result.truncated = true; return false; }
            result.edges.push_back(edge);
            const auto target = edge.from == vertex ? edge.to : edge.from;
            if (!visited[target]) {
                visited[target] = true;
                work.emplace_back(target, depth + 1);
                result.vertices.push_back(target);
            }
            return true;
        };
        if (query.origin != LinkFilter::Authored) {
            for (const auto index : graph.At(vertex).relations) {
                if (imported[index]) continue;
                imported[index] = true;
                if (!append(Imported(graph.edges[index]))) return result;
            }
        }
        if (AllowsOrigin(query.origin, RelationOrigin::Authored)) {
            for (const auto index : overlay.Incident(vertex)) {
                if (authored[index]) continue;
                authored[index] = true;
                const auto& fields = overlay.Links()[index].fields;
                const auto pair = overlay.Resolve(fields);
                if (pair.from && pair.to && !append({*pair.from, *pair.to, RelationName(fields.kind), RelationOrigin::Authored,
                    fields.direction == LinkDirection::Directed, fields.intensity})) return result;
            }
        }
    }
    return result;
}
}  // namespace explorer
