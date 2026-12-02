#include "Graph.hpp"
#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace explorer {
namespace {
using Json = nlohmann::json;
constexpr std::string_view Contract = "catgirl.graph/1";

std::string DisplayValue(const Json& node) {
    if (!node.contains("value")) return {};
    const auto& value = node.at("value");
    return value.is_string() ? value.get<std::string>() : value.dump();
}
}

Graph Graph::Load(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read the graph dataset: " + file.string());
    auto document = Json::parse(stream);
    if (document.at("contract").get<std::string>() != Contract) throw std::runtime_error("Unsupported graph dataset");
    Graph graph;
    for (const auto& row : document.at("vertices")) {
        Node node{
            row.at("id"), row.at("kind"), row.at("label"), row.at("source"),
            row.at("pointer"), row.at("type"), row.at("group"), row.at("sourceId"),
            DisplayValue(row), row.at("depth"), {}, {}, {}};
        if (node.id.empty() || !graph.ids.emplace(node.id, graph.nodes.size()).second) {
            throw std::runtime_error("Duplicate or empty vertex ID: " + node.id);
        }
        graph.nodes.push_back(std::move(node));
    }
    graph.root = graph.ids.at(document.at("root").get<std::string>());
    if (graph.nodes[graph.root].depth != 0) throw std::runtime_error("Root must have depth zero");
    for (const auto& row : document.at("edges")) {
        Edge edge{
            graph.ids.at(row.at("from").get<std::string>()),
            graph.ids.at(row.at("to").get<std::string>()),
            row.at("type"), row.at("qualifier"), row.at("weight"), {}};
        if (const auto proof = row.find("provenance"); proof != row.end()) {
            Derivation derivation{proof->at("rule"), {}, {}};
            std::unordered_set<Vertex> declarations;
            for (const auto& id : proof->at("declarations")) {
                const auto declaration = graph.ids.at(id.get<std::string>());
                if (!declarations.insert(declaration).second) throw std::runtime_error("Duplicate derivation declaration");
                derivation.declarations.push_back(declaration);
            }
            if (edge.type == "contains" || derivation.rule.empty() || !proof->at("declarations").is_array() ||
                derivation.declarations.empty()) throw std::runtime_error("Invalid relation derivation");
            if (proof->contains("scope")) derivation.scope = graph.ids.at(proof->at("scope").get<std::string>());
            edge.derivation = std::move(derivation);
        }
        if (edge.type != "contains") {
            graph.AddRelation(std::move(edge));
            continue;
        }
        auto& child = graph.nodes[edge.to];
        auto& parent = graph.nodes[edge.from];
        if (edge.to == graph.root || child.parent || child.depth <= parent.depth || child.depth != parent.depth + 1) {
            throw std::runtime_error("Invalid hierarchical edge to " + child.id);
        }
        child.parent = edge.from;
        parent.children.push_back(edge.to);
        graph.edges.push_back(std::move(edge));
    }
    for (Vertex index = 0; index < graph.nodes.size(); ++index) {
        if (index != graph.root && !graph.nodes[index].parent) {
            throw std::runtime_error("Missing hierarchical parent for " + graph.nodes[index].id);
        }
    }
    if (const auto layout = document.find("layout"); layout != document.end()) {
        const auto& counts = layout->at("leafCounts");
        if (!counts.is_object()) throw std::runtime_error("Expected layout leaf counts by canonical ID");
        for (const auto& row : counts.items()) {
            const auto vertex = graph.ids.at(row.key());
            if (vertex == graph.root || !row.value().is_number_unsigned() || row.value() == 0) {
                throw std::runtime_error("Invalid layout leaf count for " + row.key());
            }
            graph.layoutLeafCounts.emplace(vertex, row.value().get<std::size_t>());
        }
    }
    std::unordered_set<std::string> dimensionNames;
    std::unordered_set<Vertex> axisIds;
    for (const auto& row : document.at("dimensions")) {
        Dimension axis{graph.ids.at(row.at("vertex").get<std::string>()), row.at("name"),
                       row.at("enumeratedCardinality"), row.at("declaredChoiceCount"),
                       row.at("multiple"), row.at("customEntries"), {}, {}};
        if (row.contains("optionDomain")) axis.domain = graph.ids.at(row.at("optionDomain").get<std::string>());
        std::unordered_set<std::string> choices;
        for (const auto& choice : row.at("choices")) {
            axis.choices.push_back(graph.ids.at(choice.at("vertex").get<std::string>()));
            choices.insert(choice.at("sourceId").get<std::string>());
        }
        if (choices.size() != axis.cardinality || row.at("choices").size() != axis.declarations ||
            !dimensionNames.insert(axis.name).second || !axisIds.insert(axis.axis).second) {
            throw std::runtime_error("Invalid cardinality or duplicate dimension: " + axis.name);
        }
        graph.dimensions.push_back(std::move(axis));
    }
    return graph;
}

void Graph::AddRelation(Edge edge) {
    if (edge.type.empty() || edge.type == "contains" || !std::isfinite(edge.weight)) {
        throw std::invalid_argument("A relation needs a non-hierarchical type and a finite weight");
    }
    auto& from = nodes.at(edge.from);
    auto& to = nodes.at(edge.to);
    const auto index = edges.size();
    edges.push_back(std::move(edge));
    from.relations.push_back(index);
    if (&from != &to) to.relations.push_back(index);
}
}  // namespace explorer
