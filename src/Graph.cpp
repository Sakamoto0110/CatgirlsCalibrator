#include "GraphEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace explorer {
namespace {
using Json = EngineJson;
using Clock = std::chrono::steady_clock;

double Milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string DisplayValue(const Json& node) {
    if (!node.contains("value")) return {};
    const auto& value = node.at("value");
    return value.is_string() ? value.get<std::string>() : value.dump();
}

Vertex Resolve(const Graph& graph, const Json& id) {
    return graph.ids.at(id.get_ref<const std::string&>());
}

CoOccurrence ReadCoOccurrence(const Graph& graph, const Json& row) {
    CoOccurrence observation{row.at("frequency"), row.at("applicability"), {}};
    for (const auto& fields : row.at("contexts")) {
        CoOccurrenceContext context{Resolve(graph, fields.at("fromAxis")), Resolve(graph, fields.at("toAxis")), {}, {}};
        for (const auto& id : fields.at("prefabs")) context.prefabs.push_back(Resolve(graph, id));
        if (fields.contains("requiredTheme")) context.requiredTheme = Resolve(graph, fields.at("requiredTheme"));
        observation.contexts.push_back(std::move(context));
    }
    return observation;
}
}  // namespace

Graph Graph::Load(const std::filesystem::path& file, GraphLoadTimings* timings) {
    const auto start = Clock::now();
    const auto catalog = EngineCatalog::FromGraph(file);
    const auto openMs = Milliseconds(start);
    auto graph = FromCatalog(catalog, timings);
    if (timings) timings->parseMs += openMs;
    return graph;
}

Graph Graph::FromCatalog(const EngineCatalog& catalog, GraphLoadTimings* timings) {
    const auto start = Clock::now();
    double readMs = 0;
    const auto read = [&](cge_graph_section section, std::size_t first = 0, std::size_t count = 0) {
        const auto sectionStart = Clock::now();
        auto result = catalog.ReadGraph(section, first, count);
        readMs += Milliseconds(sectionStart);
        return result;
    };
    const auto readRows = [&](cge_graph_section section, std::size_t total, auto add) {
        // Keep the JSON working set bounded for the scale catalogs.
        constexpr std::size_t batchSize = 2048;
        for (std::size_t first = 0; first < total;) {
            const auto count = (std::min)(batchSize, total - first);
            const auto rows = read(section, first, count);
            if (!rows.is_array() || rows.size() != count)
                throw std::runtime_error("Incomplete CatgirlGraphEngine graph section");
            for (const auto& row : rows) add(row);
            first += count;
        }
    };

    const auto metadata = read(CGE_GRAPH_METADATA);
    const auto& statistics = metadata.at("statistics");
    const auto vertices = statistics.at("vertices").get<std::size_t>();
    const auto edges = statistics.at("edges").get<std::size_t>();
    const auto dimensions = statistics.at("dimensions").get<std::size_t>();

    Graph graph;
    graph.catalog_ = std::make_shared<EngineCatalog>(catalog);
    graph.relationRoles_ = read(CGE_GRAPH_RELATION_ROLES).get<decltype(graph.relationRoles_)>();
    graph.nodes.reserve(vertices);
    graph.ids.reserve(vertices);
    readRows(CGE_GRAPH_VERTICES, vertices, [&](const Json& row) {
        const auto& id = row.at("id").get_ref<const std::string&>();
        if (!graph.ids.emplace(id, graph.nodes.size()).second)
            throw std::runtime_error("Duplicate CatgirlGraphEngine vertex ID: " + id);
        graph.nodes.push_back({id, row.at("kind"), row.at("label"), row.at("source"),
            row.at("pointer"), row.at("type"), row.at("group"), row.at("sourceId"),
            DisplayValue(row), row.at("depth"), {}, {}, {}});
    });
    graph.root = Resolve(graph, metadata.at("root"));

    graph.edges.reserve(edges);
    readRows(CGE_GRAPH_EDGES, edges, [&](const Json& row) {
        Edge edge{Resolve(graph, row.at("from")), Resolve(graph, row.at("to")),
            row.at("type"), row.at("qualifier"), row.at("weight"), {}};
        if (!graph.relationRoles_.contains(edge.type))
            throw std::runtime_error("CatgirlGraphEngine omitted the relation role: " + edge.type);
        edge.directed = row.value("direction", std::string("directed")) == "directed";
        if (const auto proof = row.find("provenance"); proof != row.end()) {
            Derivation derivation{proof->at("rule"), {}, {}, {}};
            for (const auto& id : proof->at("declarations")) derivation.declarations.push_back(Resolve(graph, id));
            if (proof->contains("scope")) derivation.scope = Resolve(graph, proof->at("scope"));
            if (proof->contains("coOccurrence")) derivation.coOccurrence = ReadCoOccurrence(graph, proof->at("coOccurrence"));
            edge.derivation = std::move(derivation);
        }
        if (edge.type != "contains") {
            graph.AddRelation(std::move(edge));
            return;
        }
        graph.nodes[edge.to].parent = edge.from;
        graph.nodes[edge.from].children.push_back(edge.to);
        graph.edges.push_back(std::move(edge));
    });

    const auto layout = read(CGE_GRAPH_LAYOUT);
    if (!layout.empty()) {
        for (const auto& [id, count] : layout.at("leafCounts").items())
            graph.layoutLeafCounts.emplace(graph.ids.at(id), count.get<std::size_t>());
        for (const auto key : {"annotationLeaves", "annotationSubtrees", "secondaryAnnotationSubtrees"}) {
            const auto entries = layout.find(key);
            if (entries == layout.end()) continue;
            for (const auto& id : *entries) {
                const auto vertex = Resolve(graph, id);
                graph.layoutAnnotationLeaves.insert(vertex);
                if (std::string_view(key) == "secondaryAnnotationSubtrees")
                    graph.layoutSecondaryAnnotations.insert(vertex);
            }
        }
    }

    graph.dimensions.reserve(dimensions);
    readRows(CGE_GRAPH_DIMENSIONS, dimensions, [&](const Json& row) {
        Dimension axis{Resolve(graph, row.at("vertex")), row.at("name"),
                       row.at("enumeratedCardinality"), row.at("declaredChoiceCount"),
                       row.at("multiple"), row.at("customEntries"), {}, {}};
        if (row.contains("optionDomain")) axis.domain = Resolve(graph, row.at("optionDomain"));
        for (const auto& choice : row.at("choices")) axis.choices.push_back(Resolve(graph, choice.at("vertex")));
        graph.dimensions.push_back(std::move(axis));
    });

    if (timings) {
        timings->parseMs = readMs;
        timings->indexMs = Milliseconds(start) - readMs;
    }
    return graph;
}

const EngineCatalog& Graph::Catalog() const {
    if (!catalog_) throw std::logic_error("The visual graph has no canonical catalog");
    return *catalog_;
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
