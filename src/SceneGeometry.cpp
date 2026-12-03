#include "SceneGeometry.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace explorer {
namespace {
void Face(pixie::Mesh3D& mesh, pxVec3 a, pxVec3 b, pxVec3 c) {
    const auto normal = pxVec3f(glm::normalize(glm::cross(b - a, c - a)));
    const auto index = static_cast<std::uint32_t>(mesh.vertices.size());
    for (const auto point : {a, b, c}) mesh.vertices.push_back({pxVec3f(point), normal});
    mesh.triangles.push_back({index, index + 1, index + 2});
}

void Marker(pixie::Mesh3D& mesh, pxVec3 position, double radius) {
    const pxVec3 up{0, radius, 0};
    const std::array<pxVec3, 4> ring{{{radius, 0, 0}, {0, 0, -radius},
                                      {-radius, 0, 0}, {0, 0, radius}}};
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const auto a = position + ring[i];
        const auto b = position + ring[(i + 1) % ring.size()];
        Face(mesh, b, a, position + up);
        Face(mesh, a, b, position - up);
    }
}

}  // namespace

void Beam(pixie::Mesh3D& mesh, pxVec3 a, pxVec3 b, double width) {
    const auto direction = b - a;
    if (glm::dot(direction, direction) < 1e-14) return;
    const auto axis = glm::normalize(direction);
    const auto basis = std::abs(axis.y) > 0.9 ? pxVec3(1, 0, 0) : pxVec3(0, 1, 0);
    const auto u = glm::normalize(glm::cross(axis, basis)) * width;
    const auto v = glm::cross(axis, u);
    const std::array<pxVec3, 4> offsets{{u + v, -u + v, -u - v, u - v}};
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        const auto j = (i + 1) % offsets.size();
        Face(mesh, a + offsets[i], a + offsets[j], b + offsets[j]);
        Face(mesh, a + offsets[i], b + offsets[j], b + offsets[i]);
    }
}

void Outline(pixie::Mesh3D& mesh, const Box& box, double width) {
    std::array<pxVec3, 8> corners;
    for (int i = 0; i < 8; ++i) {
        corners[i] = {i & 1 ? box.high.x : box.low.x, i & 2 ? box.high.y : box.low.y,
                      i & 4 ? box.high.z : box.low.z};
    }
    for (int i = 0; i < 8; ++i) {
        for (const int bit : {1, 2, 4}) {
            if (!(i & bit)) Beam(mesh, corners[i], corners[i | bit], width);
        }
    }
}

pixie::MeshDraw3D DrawMesh(const pixie::MeshBuffer3D& mesh, pxVec3f color) {
    pixie::MeshDraw3D draw;
    draw.mesh = &mesh;
    draw.material.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    draw.material.emissive = color;
    draw.material.doubleSided = true;
    draw.castsShadow = false;
    draw.receivesShadow = false;
    return draw;
}

namespace {
constexpr std::size_t BatchSize = 2048;
constexpr std::size_t EdgeTileSize = 8192;
constexpr std::size_t NoBatch = std::numeric_limits<std::size_t>::max();

using Clock = std::chrono::steady_clock;
double Elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

enum class Kind { Marker, Volume, Structural, Imported, Authored };

struct Route {
    std::size_t item;
    Vertex from, to;
    bool operator==(const Route&) const = default;
};

// The original buffer stays allocated. A mixed batch may also own a single
// replacement for its current visibility and remapped endpoints.
struct Batch {
    Kind kind;
    pxVec3f color;
    std::vector<std::size_t> items;
    pixie::MeshBuffer3D original, replacement;
    std::vector<Route> replacementRoutes;
    std::size_t originalTriangles = 0, originalBytes = 0, replacementTriangles = 0, replacementBytes = 0;
    bool visible = true, mixed = false, pending = false;
};

struct FoldBox {
    pixie::MeshBuffer3D mesh;
    std::size_t triangles = 0, bytes = 0;
};

pxVec3f LinkColor(RelationOrigin origin, std::string_view type) {
    if (origin == RelationOrigin::Authored) return ToMeshColor(RelationColor(type)) * 0.7f;
    if (type == "co-occurrence") return {0.47f, 0.34f, 0.16f};
    if (origin == RelationOrigin::Derived) return {0.13f, 0.33f, 0.36f};
    return {0.13f, 0.085f, 0.19f};
}

void Connection(pixie::Mesh3D& mesh, const VisibleRelation& link, pxVec3 from, pxVec3 to) {
    const auto width = link.intensity ? 0.035 + *link.intensity * 0.065 :
        link.origin == RelationOrigin::Authored ? 0.055 : 0.026;
    if (link.from == link.to) {
        const auto left = from + pxVec3(0.8, 1.2, 0.4);
        const auto right = to + pxVec3(-0.8, 1.2, 0.4);
        Beam(mesh, from, left, width);
        Beam(mesh, left, right, width);
        Beam(mesh, right, to, width);
    } else Beam(mesh, from, to, width);
}
}  // namespace

struct SceneGeometry::Cache {
    Cache(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout, ScaleRenderTrace* trace)
        : graph(graph), map(map), layout(layout), trace(trace),
          markerBatch(graph.nodes.size(), NoBatch), volumeBatch(graph.nodes.size(), NoBatch),
          structuralBatch(graph.nodes.size(), NoBatch), importedBatch(graph.edges.size(), NoBatch),
          included(graph.edges.size(), true) {
        BuildBatches();
        CollectDraws(SceneHierarchy{});
    }

    Route OriginalRoute(Kind kind, std::size_t item) const {
        if (kind == Kind::Structural) return {item, *graph.At(item).parent, item};
        if (kind == Kind::Imported) {
            const auto& edge = graph.edges[item];
            return {item, edge.from, edge.to};
        }
        if (kind == Kind::Authored) return {item, authored[item].from, authored[item].to};
        return {item, item, item};
    }

    bool RouteVisible(Kind kind, Route& route, const SceneHierarchy& hierarchy) const {
        switch (kind) {
        case Kind::Marker: return hierarchy.Visible(route.from);
        case Kind::Volume: return hierarchy.Visible(route.from) && !hierarchy.Collapsed(route.from);
        case Kind::Structural: return hierarchy.Visible(route.to);
        case Kind::Imported:
            if (!included[route.item]) return false;
            break;
        case Kind::Authored:
            if (!Includes(map, query, authored[route.item])) return false;
            break;
        }
        const auto from = hierarchy.Representative(route.from), to = hierarchy.Representative(route.to);
        if (from == to && (route.from != route.to || route.from != from)) return false;
        route.from = from;
        route.to = to;
        return true;
    }

    void Upload(const pixie::Mesh3D& mesh, pixie::MeshBuffer3D& buffer, Kind kind,
                std::size_t& triangles, std::size_t& bytes) {
        const auto start = Clock::now();
        triangles = mesh.triangles.size();
        bytes = mesh.vertices.size() * sizeof(pixie::MeshVertex3D) + triangles * sizeof(pixie::Triangle3D);
        if (triangles && !buffer.Create(mesh)) throw std::runtime_error("Cannot upload a graph geometry batch");
        if (!triangles) buffer.Destroy();
        if (!trace || !triangles) return;
        auto& elapsed = kind == Kind::Structural ? trace->hierarchyUploadMs :
            kind == Kind::Imported || kind == Kind::Authored ? trace->linksUploadMs : trace->markersUploadMs;
        elapsed += Elapsed(start);
        trace->rebuiltTriangles += triangles;
        trace->uploadedBytes += bytes;
        ++trace->uploadedBatches;
    }

    void BuildMesh(Kind kind, std::span<const Route> routes, pixie::MeshBuffer3D& buffer,
                   std::size_t& triangles, std::size_t& bytes) {
        const auto start = Clock::now();
        pixie::Mesh3D mesh;
        const auto facesPerItem = kind == Kind::Volume ? 96u : 8u;
        mesh.triangles.reserve(routes.size() * facesPerItem);
        mesh.vertices.reserve(routes.size() * facesPerItem * 3);
        for (const auto& route : routes) {
            const auto& place = layout[route.from];
            switch (kind) {
            case Kind::Marker: Marker(mesh, place.position, place.radius); break;
            case Kind::Volume: Outline(mesh, place.volume, graph.At(route.from).depth == 1 ? 0.10 : 0.035); break;
            case Kind::Structural: Beam(mesh, place.position, layout[route.to].position, 0.043); break;
            case Kind::Imported: Connection(mesh, Imported(graph.edges[route.item]), place.position, layout[route.to].position); break;
            case Kind::Authored: Connection(mesh, authored[route.item], place.position, layout[route.to].position); break;
            }
        }
        if (trace) {
            auto& elapsed = kind == Kind::Structural ? trace->hierarchyBuildMs :
                kind == Kind::Imported || kind == Kind::Authored ? trace->linksBuildMs : trace->markersBuildMs;
            elapsed += Elapsed(start);
        }
        Upload(mesh, buffer, kind, triangles, bytes);
    }

    void BuildOriginal(Batch& batch) {
        std::vector<Route> routes;
        routes.reserve(batch.items.size());
        for (const auto item : batch.items) routes.push_back(OriginalRoute(batch.kind, item));
        BuildMesh(batch.kind, routes, batch.original, batch.originalTriangles, batch.originalBytes);
    }

    void AddBatches(Kind kind, pxVec3f color, const std::vector<std::size_t>& items, std::vector<std::size_t>& index) {
        auto entries = std::span(items);
        while (!entries.empty()) {
            const auto next = entries.first(std::min(entries.size(), BatchSize));
            const auto id = batches.size();
            auto& batch = batches.emplace_back();
            batch.kind = kind;
            batch.color = color;
            batch.items.assign(next.begin(), next.end());
            for (const auto item : next) index[item] = id;
            BuildOriginal(batch);
            entries = entries.subspan(next.size());
        }
    }

    void BuildBatches() {
        // Contiguous DFS ranges keep whole subtrees in the same batches.
        std::vector<Vertex> depthOrder;
        depthOrder.reserve(graph.nodes.size());
        const auto& sources = graph.At(graph.root).children;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            std::vector<Vertex> markers, volumes, pending{sources[i]};
            while (!pending.empty()) {
                const auto vertex = pending.back();
                pending.pop_back();
                const auto& node = graph.At(vertex);
                markers.push_back(vertex);
                if (node.depth <= 2 && !node.children.empty()) volumes.push_back(vertex);
                pending.insert(pending.end(), node.children.rbegin(), node.children.rend());
            }
            AddBatches(Kind::Marker, SourceColor(i), markers, markerBatch);
            AddBatches(Kind::Volume, SourceColor(i) * 0.39f, volumes, volumeBatch);
            depthOrder.insert(depthOrder.end(), markers.begin(), markers.end());
        }
        AddBatches(Kind::Marker, {0.65f, 0.76f, 0.87f}, {graph.root}, markerBatch);
        AddBatches(Kind::Structural, {0.048f, 0.090f, 0.15f}, depthOrder, structuralBatch);

        std::vector<std::size_t> tile(graph.nodes.size());
        for (std::size_t i = 0; i < depthOrder.size(); ++i) tile[depthOrder[i]] = (i + 1) / EdgeTileSize;
        using Key = std::tuple<RelationOrigin, std::string_view, std::size_t, std::size_t>;
        std::map<Key, std::vector<std::size_t>> groups;
        for (std::size_t i = 0; i < graph.edges.size(); ++i) {
            const auto& edge = graph.edges[i];
            if (edge.type == "contains") continue;
            const auto tiles = std::minmax(tile[edge.from], tile[edge.to]);
            const auto type = edge.type == "co-occurrence" ? std::string_view(edge.type) : std::string_view{};
            groups[{Imported(edge).origin, type, tiles.first, tiles.second}].push_back(i);
        }
        for (const auto& [key, items] : groups) {
            const auto& [origin, type, first, second] = key;
            AddBatches(Kind::Imported, LinkColor(origin, type), items, importedBatch);
        }
    }

    void Mark(Batch& batch) {
        if (batch.pending) return;
        batch.pending = true;
        pending.push_back(&batch);
    }

    void Mark(std::size_t index) {
        if (index != NoBatch) Mark(batches[index]);
    }

    void Refresh(Batch& batch, const SceneHierarchy& hierarchy) {
        if (trace) ++trace->visitedBatches;
        batch.pending = false;
        std::vector<Route> routes;
        routes.reserve(batch.items.size());
        bool changed = false;
        for (const auto item : batch.items) {
            const auto original = OriginalRoute(batch.kind, item);
            auto route = original;
            if (RouteVisible(batch.kind, route, hierarchy)) {
                routes.push_back(route);
                changed |= route != original;
            }
        }
        batch.visible = !routes.empty();
        batch.mixed = batch.visible && (changed || routes.size() != batch.items.size());
        if (!batch.mixed) {
            if (batch.replacementBytes) batch.replacement.Destroy();
            batch.replacementBytes = batch.replacementTriangles = 0;
            if (!batch.replacementRoutes.empty()) std::vector<Route>{}.swap(batch.replacementRoutes);
        } else if (routes != batch.replacementRoutes) {
            BuildMesh(batch.kind, routes, batch.replacement, batch.replacementTriangles, batch.replacementBytes);
            batch.replacementRoutes = std::move(routes);
        }
    }

    void UpdateFoldBox(Vertex vertex, const SceneHierarchy& hierarchy) {
        const bool visible = hierarchy.Visible(vertex) && hierarchy.Collapsed(vertex);
        if (!visible) {
            folds.erase(vertex);
        } else if (const auto [entry, created] = folds.try_emplace(vertex); created) {
            const auto start = Clock::now();
            pixie::Mesh3D mesh;
            Outline(mesh, layout[vertex].volume, 0.065);
            if (trace) trace->markersBuildMs += Elapsed(start);
            auto& box = entry->second;
            Upload(mesh, box.mesh, Kind::Volume, box.triangles, box.bytes);
        }
    }

    void UpdateVisibility(const SceneHierarchy& hierarchy) {
        if (hierarchy.Revision() == revision + 1) {
            if (trace) trace->changedRepresentatives = hierarchy.Changes().size();
            for (const auto& [vertex, previous] : hierarchy.Changes()) {
                if ((previous == vertex) != hierarchy.Visible(vertex)) {
                    Mark(markerBatch[vertex]);
                    Mark(volumeBatch[vertex]);
                    Mark(structuralBatch[vertex]);
                    if (hierarchy.Collapsed(vertex)) UpdateFoldBox(vertex, hierarchy);
                }
                for (const auto edge : graph.At(vertex).relations) {
                    if (included[edge]) Mark(importedBatch[edge]);
                }
                if (const auto found = authoredIncident.find(vertex); found != authoredIncident.end()) {
                    for (auto* batch : found->second) Mark(*batch);
                }
            }
            for (const auto vertex : hierarchy.ChangedFolds()) {
                Mark(volumeBatch[vertex]);
                UpdateFoldBox(vertex, hierarchy);
            }
        } else {
            // Several input events can precede a frame. Recheck visibility, still
            // selecting the existing buffer wherever the routes are identical.
            for (auto& batch : batches) Mark(batch);
            for (auto& batch : authoredBatches) Mark(batch);
            for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) UpdateFoldBox(vertex, hierarchy);
        }
        revision = hierarchy.Revision();
    }

    void UpdateRelations(const ManualEditor* manual) {
        const auto start = Clock::now();
        auto next = manual ? manual->Query() : RelationQuery{};
        next.depth = 0;
        const bool filterChanged = next != query;
        query = std::move(next);
        if (filterChanged) {
            for (std::size_t i = 0; i < graph.edges.size(); ++i) {
                if (importedBatch[i] == NoBatch) continue;
                const bool enabled = Includes(map, query, Imported(graph.edges[i]));
                if (included[i] != enabled) Mark(importedBatch[i]);
                included[i] = enabled;
            }
        }
        std::vector<VisibleRelation> updated;
        if (manual) {
            for (const auto& link : manual->Overlay().Links()) {
                const auto ends = manual->Overlay().Resolve(link.fields);
                if (!ends.from || !ends.to) continue;
                updated.push_back({*ends.from, *ends.to, RelationName(link.fields.kind), RelationOrigin::Authored,
                    link.fields.direction == LinkDirection::Directed, link.fields.intensity});
            }
        }
        std::ranges::stable_sort(updated, {}, &VisibleRelation::type);
        if (trace) trace->linksFilterMs += Elapsed(start);
        if (updated == authored) {
            if (filterChanged) for (auto& batch : authoredBatches) Mark(batch);
            return;
        }
        authoredBatches.clear();
        authoredIncident.clear();
        authored = std::move(updated);
        for (std::size_t i = 0; i < authored.size(); ++i) {
            const auto& edge = authored[i];
            auto& batch = authoredBatches.emplace_back();
            batch.kind = Kind::Authored;
            batch.color = LinkColor(edge.origin, edge.type);
            batch.items = {i};
            BuildOriginal(batch);
            authoredIncident[edge.from].push_back(&batch);
            if (edge.to != edge.from) authoredIncident[edge.to].push_back(&batch);
            Mark(batch);
        }
        authoredChanged = true;
    }

    void CollectDraws(const SceneHierarchy& hierarchy) {
        sceneDraws.clear();
        linkDraws.clear();
        std::size_t markers = 0, structural = 0, links = 0, sceneTriangles = 0, linkTriangles = 0;
        std::size_t baseBytes = 0, partialBytes = 0, batchBytes = 0;
        const auto collect = [&](const Batch& batch) {
            baseBytes += batch.originalBytes;
            partialBytes += batch.replacementBytes;
            batchBytes += sizeof(Batch) + batch.items.capacity() * sizeof(std::size_t) +
                batch.replacementRoutes.capacity() * sizeof(Route);
            if (!batch.visible) return;
            const auto& mesh = batch.mixed ? batch.replacement : batch.original;
            const auto items = batch.mixed ? batch.replacementRoutes.size() : batch.items.size();
            const auto triangles = batch.mixed ? batch.replacementTriangles : batch.originalTriangles;
            if (batch.kind == Kind::Imported || batch.kind == Kind::Authored) {
                if (mesh.IsValid()) linkDraws.push_back(DrawMesh(mesh, batch.color));
                links += items;
                linkTriangles += triangles;
            } else {
                if (mesh.IsValid()) sceneDraws.push_back(DrawMesh(mesh, batch.color));
                if (batch.kind == Kind::Marker) markers += items;
                if (batch.kind == Kind::Structural) structural += items;
                sceneTriangles += triangles;
            }
        };
        for (const auto& batch : batches) collect(batch);
        for (const auto& batch : authoredBatches) collect(batch);
        for (const auto& [vertex, box] : folds) {
            sceneDraws.push_back(DrawMesh(box.mesh, {0.65f, 0.48f, 0.24f}));
            sceneTriangles += box.triangles;
            partialBytes += box.bytes;
            batchBytes += sizeof(Vertex) + sizeof(FoldBox);
        }
        if (!trace) return;
        trace->markers = markers;
        trace->hierarchyEdges = structural;
        trace->semanticEdges = links;
        trace->sceneTriangles = sceneTriangles;
        trace->semanticTriangles = linkTriangles;
        trace->baseGeometryBytes = baseBytes;
        trace->partialGeometryBytes = partialBytes;
        trace->visibleBatches = sceneDraws.size() + linkDraws.size();
        trace->visibilityIndexBytes = hierarchy.IndexBytes();
        trace->cacheCpuBytes = batchBytes + (markerBatch.capacity() + volumeBatch.capacity() +
            structuralBatch.capacity() + importedBatch.capacity()) * sizeof(std::size_t) + included.capacity() / 8 +
            (sceneDraws.capacity() + linkDraws.capacity()) * sizeof(pixie::MeshDraw3D) +
            pending.capacity() * sizeof(Batch*) + authored.capacity() * sizeof(VisibleRelation);
        for (const auto& [vertex, adjacent] : authoredIncident)
            trace->cacheCpuBytes += sizeof(vertex) + sizeof(adjacent) + adjacent.capacity() * sizeof(Batch*);
    }

    void Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged) {
        authoredChanged = false;
        if (relationInputsChanged) UpdateRelations(manual);
        const bool visibilityChanged = revision != hierarchy.Revision();
        if (visibilityChanged) UpdateVisibility(hierarchy);
        for (auto* batch : pending) Refresh(*batch, hierarchy);
        if (!pending.empty() || visibilityChanged || authoredChanged) {
            pending.clear();
            CollectDraws(hierarchy);
        }
    }

    const Graph& graph;
    const SemanticMap& map;
    std::span<const Placement> layout;
    ScaleRenderTrace* trace;
    std::deque<Batch> batches, authoredBatches;
    std::vector<std::size_t> markerBatch, volumeBatch, structuralBatch, importedBatch;
    std::vector<bool> included;
    RelationQuery query;
    std::vector<VisibleRelation> authored;
    std::unordered_map<Vertex, std::vector<Batch*>> authoredIncident;
    std::vector<Batch*> pending;
    std::map<Vertex, FoldBox> folds;
    std::vector<pixie::MeshDraw3D> sceneDraws, linkDraws;
    std::size_t revision = 0;
    bool authoredChanged = false;
};

SceneGeometry::SceneGeometry(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout,
                             ScaleRenderTrace* trace) : cache_(std::make_unique<Cache>(graph, map, layout, trace)) {}

SceneGeometry::~SceneGeometry() = default;

void SceneGeometry::Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged) {
    cache_->Update(hierarchy, manual, relationInputsChanged);
}

std::span<const pixie::MeshDraw3D> SceneGeometry::SceneDraws() const { return cache_->sceneDraws; }
std::span<const pixie::MeshDraw3D> SceneGeometry::LinkDraws() const { return cache_->linkDraws; }
}  // namespace explorer
