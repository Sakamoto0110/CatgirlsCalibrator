#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace explorer {
using Vertex = std::size_t;

struct Node {
    std::string id, kind, label, source, pointer, type, group, sourceId, value;
    std::size_t depth;
    std::optional<Vertex> parent;
    std::vector<Vertex> children;
    std::vector<std::size_t> relations;
};

struct Derivation {
    std::string rule;
    std::vector<Vertex> declarations;
    std::optional<Vertex> scope;
};

struct Edge {
    Vertex from, to;
    std::string type, qualifier;
    double weight;
    std::optional<Derivation> derivation;
};

struct Dimension {
    Vertex axis;
    std::string name;
    std::size_t cardinality, declarations;
    bool multiple, customEntries;
    std::vector<Vertex> choices;
    std::optional<Vertex> domain;
};

class Graph {
public:
    static Graph Load(const std::filesystem::path& file);

    // Non-hierarchical edges may connect any pair, including vertices from different domains.
    void AddRelation(Edge edge);
    const Node& At(Vertex id) const { return nodes.at(id); }

    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<Dimension> dimensions;
    std::unordered_map<std::string, Vertex> ids;
    std::unordered_map<Vertex, std::size_t> layoutLeafCounts;
    Vertex root = 0;
};
}  // namespace explorer
