#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace explorer {
class EngineCatalog;
using Vertex = std::size_t;

struct Node {
    std::string id, kind, label, source, pointer, type, group, sourceId, value;
    std::size_t depth;
    std::optional<Vertex> parent;
    std::vector<Vertex> children;
    std::vector<std::size_t> relations;
};

struct CoOccurrenceContext {
    Vertex fromAxis, toAxis;
    std::vector<Vertex> prefabs;
    std::optional<Vertex> requiredTheme;
};

struct CoOccurrence {
    std::size_t frequency;
    std::string applicability;
    std::vector<CoOccurrenceContext> contexts;
};

struct Derivation {
    std::string rule;
    std::vector<Vertex> declarations;
    std::optional<Vertex> scope;
    std::optional<CoOccurrence> coOccurrence;
};

struct Edge {
    Vertex from, to;
    std::string type, qualifier;
    double weight;
    std::optional<Derivation> derivation;
    bool directed = true;
};

struct Dimension {
    Vertex axis;
    std::string name;
    std::size_t cardinality, declarations;
    bool multiple, customEntries;
    std::vector<Vertex> choices;
    std::optional<Vertex> domain;
};

struct GraphLoadTimings {
    double parseMs = 0;
    double indexMs = 0;
};

class Graph {
public:
    static Graph Load(const std::filesystem::path& file, GraphLoadTimings* timings = nullptr);
    static Graph FromCatalog(const EngineCatalog& catalog, GraphLoadTimings* timings = nullptr);
    const EngineCatalog& Catalog() const;
    std::string_view RelationRole(const std::string& type) const { return relationRoles_.at(type); }

    // Non-hierarchical edges may connect any pair, including vertices from different domains.
    void AddRelation(Edge edge);
    const Node& At(Vertex id) const { return nodes.at(id); }

    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<Dimension> dimensions;
    std::unordered_map<std::string, Vertex> ids;
    std::unordered_map<Vertex, std::size_t> layoutLeafCounts;
    std::unordered_set<Vertex> layoutAnnotationLeaves;
    std::unordered_set<Vertex> layoutSecondaryAnnotations;
    Vertex root = 0;

private:
    std::shared_ptr<const EngineCatalog> catalog_;
    std::unordered_map<std::string, std::string> relationRoles_;
};
}  // namespace explorer
