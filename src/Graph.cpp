#include "Graph.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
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

CoOccurrence ReadCoOccurrence(const Graph& graph, const Json& row) {
    CoOccurrence observation{row.at("frequency"), row.at("applicability"), {}};
    std::unordered_set<Vertex> prefabs;
    const auto resolve = [&](const Json& id) { return graph.ids.at(id.get<std::string>()); };
    if (!row.at("frequency").is_number_unsigned() || observation.applicability != "prefab-selected-unlocked" ||
        !row.at("contexts").is_array()) throw std::runtime_error("Invalid co-occurrence scope");
    for (const auto& fields : row.at("contexts")) {
        CoOccurrenceContext context{resolve(fields.at("fromAxis")), resolve(fields.at("toAxis")), {}, {}};
        if (context.fromAxis == context.toAxis || !fields.at("prefabs").is_array() || fields.at("prefabs").empty())
            throw std::runtime_error("A co-occurrence needs distinct axes and a prefab context");
        std::unordered_set<Vertex> contextPrefabs;
        for (const auto& id : fields.at("prefabs")) {
            const auto prefab = resolve(id);
            if (graph.At(prefab).source != "prefabs" || !contextPrefabs.insert(prefab).second)
                throw std::runtime_error("Invalid co-occurrence prefab evidence");
            prefabs.insert(prefab);
            context.prefabs.push_back(prefab);
        }
        if (fields.contains("requiredTheme")) context.requiredTheme = resolve(fields.at("requiredTheme"));
        observation.contexts.push_back(std::move(context));
    }
    if (prefabs.empty() || observation.frequency != prefabs.size())
        throw std::runtime_error("Co-occurrence frequency differs from its distinct prefabs");
    return observation;
}
}

Graph Graph::Load(const std::filesystem::path& file, GraphLoadTimings* timings) {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot read the graph dataset: " + file.string());
    auto document = Json::parse(stream);
    const auto parsed = Clock::now();
    if (timings) timings->parseMs = std::chrono::duration<double, std::milli>(parsed - start).count();
    if (document.at("contract").get<std::string>() != Contract) throw std::runtime_error("Unsupported graph dataset");
    Graph graph;
    const auto& vertices = document.at("vertices");
    graph.nodes.reserve(vertices.size());
    graph.ids.reserve(vertices.size());
    for (const auto& row : vertices) {
        Node node{
            row.at("id"), row.at("kind"), row.at("label"), row.at("source"),
            row.at("pointer"), row.at("type"), row.at("group"), row.at("sourceId"),
            DisplayValue(row), row.at("depth"), {}, {}, {}};
        if (node.id.empty() || !graph.ids.emplace(node.id, graph.nodes.size()).second) {
            throw std::runtime_error("Duplicate or empty vertex ID: " + node.id);
        }
        graph.nodes.push_back(std::move(node));
    }
    document.erase("vertices");
    graph.root = graph.ids.at(document.at("root").get<std::string>());
    if (graph.nodes[graph.root].depth != 0) throw std::runtime_error("Root must have depth zero");
    const auto& edges = document.at("edges");
    graph.edges.reserve(edges.size());
    for (const auto& row : edges) {
        Edge edge{
            graph.ids.at(row.at("from").get<std::string>()),
            graph.ids.at(row.at("to").get<std::string>()),
            row.at("type"), row.at("qualifier"), row.at("weight"), {}};
        const auto direction = row.value("direction", std::string("directed"));
        if (direction != "directed" && direction != "undirected") throw std::runtime_error("Invalid edge direction");
        edge.directed = direction == "directed";
        if (const auto proof = row.find("provenance"); proof != row.end()) {
            Derivation derivation{proof->at("rule"), {}, {}, {}};
            std::unordered_set<Vertex> declarations;
            for (const auto& id : proof->at("declarations")) {
                const auto declaration = graph.ids.at(id.get<std::string>());
                if (!declarations.insert(declaration).second) throw std::runtime_error("Duplicate derivation declaration");
                derivation.declarations.push_back(declaration);
            }
            if (edge.type == "contains" || derivation.rule.empty() || !proof->at("declarations").is_array() ||
                derivation.declarations.empty()) throw std::runtime_error("Invalid relation derivation");
            if (proof->contains("scope")) derivation.scope = graph.ids.at(proof->at("scope").get<std::string>());
            if (proof->contains("coOccurrence")) derivation.coOccurrence = ReadCoOccurrence(graph, proof->at("coOccurrence"));
            edge.derivation = std::move(derivation);
        }
        const bool observed = edge.derivation && edge.derivation->coOccurrence.has_value();
        if (observed != (edge.type == "co-occurrence") ||
            (observed && (edge.directed || graph.At(edge.from).id >= graph.At(edge.to).id ||
                          edge.derivation->rule != "prefab-default-co-occurrence")))
            throw std::runtime_error("Co-occurrence must have undirected canonical endpoints and prefab evidence");
        if (edge.type != "contains") {
            graph.AddRelation(std::move(edge));
            continue;
        }
        auto& child = graph.nodes[edge.to];
        auto& parent = graph.nodes[edge.from];
        if (!edge.directed || edge.to == graph.root || child.parent || child.depth <= parent.depth || child.depth != parent.depth + 1) {
            throw std::runtime_error("Invalid hierarchical edge to " + child.id);
        }
        child.parent = edge.from;
        parent.children.push_back(edge.to);
        graph.edges.push_back(std::move(edge));
    }
    document.erase("edges");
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
        const auto annotations = layout->value("annotationLeaves", Json::array());
        if (!annotations.is_array()) throw std::runtime_error("Expected canonical annotation leaf IDs");
        for (const auto& id : annotations) {
            const auto vertex = graph.ids.at(id.get<std::string>());
            const auto& node = graph.At(vertex);
            if (!node.parent || node.type != "string" || !node.children.empty() ||
                !graph.layoutAnnotationLeaves.insert(vertex).second)
                throw std::runtime_error("Invalid layout annotation leaf: " + node.id);
        }
        const auto reserved = layout->value("annotationSubtrees", Json::array());
        if (!reserved.is_array()) throw std::runtime_error("Expected canonical annotation subtree IDs");
        for (const auto& id : reserved) {
            const auto vertex = graph.ids.at(id.get<std::string>());
            const auto& node = graph.At(vertex);
            if (node.parent != graph.root || node.type != "object" || node.children.empty() ||
                !graph.layoutAnnotationLeaves.insert(vertex).second)
                throw std::runtime_error("Invalid layout annotation subtree: " + node.id);
        }
        for (const auto vertex : graph.layoutAnnotationLeaves) {
            const auto& siblings = graph.At(*graph.At(vertex).parent).children;
            if (std::ranges::all_of(siblings, [&](Vertex child) { return graph.layoutAnnotationLeaves.contains(child); }))
                throw std::runtime_error("A layout annotation needs a retained sibling");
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
    if (timings) timings->indexMs = std::chrono::duration<double, std::milli>(Clock::now() - parsed).count();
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
