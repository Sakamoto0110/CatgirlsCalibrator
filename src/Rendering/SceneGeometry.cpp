#include "SceneGeometry.hpp"
#include "VertexMarkers.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <limits>
#include <numbers>
#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace explorer {
namespace {
void Face(pixie::Mesh3D& mesh, pxVec3 a, pxVec3 b, pxVec3 c) {
    const auto normal = pxVec3f(glm::normalize(glm::cross(b - a, c - a)));
    const auto index = static_cast<std::uint32_t>(mesh.vertices.size());
    for (const auto point : {a, b, c}) mesh.vertices.push_back({pxVec3f(point), normal});
    mesh.triangles.push_back({index, index + 1, index + 2});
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

void Outline(std::vector<EdgeSegment>& segments, const ClusterSphere& sphere, pxVec3f color, float width) {
    constexpr int Segments = 64;
    const EdgeStyle style{{color, width}, {0.9f, 0.0f, 0.0f, 0.0f}};
    for (int axis = 0; axis < 3; ++axis) {
        auto previous = sphere.center;
        previous[(axis + 1) % 3] += sphere.radius;
        for (int step = 1; step <= Segments; ++step) {
            const auto angle = 2.0 * std::numbers::pi * step / Segments;
            auto point = sphere.center;
            point[(axis + 1) % 3] += sphere.radius * std::cos(angle);
            point[(axis + 2) % 3] += sphere.radius * std::sin(angle);
            segments.push_back({pxVec3f(previous), pxVec3f(point), style});
            previous = point;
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

enum class Kind { Volume, Structural, Imported, Authored };

struct Route {
    std::size_t item;
    Vertex from, to;
    bool operator==(const Route&) const = default;
};

struct BatchBuffer {
    pixie::MeshBuffer3D volume;
    EdgeBuffer edges;
    std::size_t triangles = 0, bytes = 0;

    void Reset() {
        volume.Destroy();
        edges.Reset();
        triangles = bytes = 0;
    }
};

// The original buffer stays allocated. A mixed batch may also own a single
// replacement for its current visibility and remapped endpoints.
struct Batch {
    Kind kind;
    pxVec3f color;
    std::vector<std::size_t> items;
    BatchBuffer original, replacement;
    std::vector<Route> replacementRoutes;
    bool visible = true, mixed = false, pending = false, geometryChanged = false;
};

struct FoldBox {
    pixie::MeshBuffer3D mesh;
    EdgeBuffer outline;
    std::size_t triangles = 0, bytes = 0;
};

void Connection(std::vector<EdgeSegment>& segments, const VisibleRelation& link, const Placement& a,
                const Placement& b, bool connected, EdgeLayer layer = EdgeLayer::Base) {
    const auto style = RelationEdgeStyle(link, layer);
    const auto from = pxVec3f(a.position), to = pxVec3f(b.position);
    if (link.from == link.to) {
        if (connected) {
            AddEdgeLoop(segments, a.position, a.radius, style);
            return;
        }
        const auto left = from + pxVec3f(0.8f, 1.2f, 0.4f);
        const auto right = to + pxVec3f(-0.8f, 1.2f, 0.4f);
        segments.push_back({from, left, style});
        segments.push_back({left, right, style});
        segments.push_back({right, to, style});
    } else segments.push_back({from, to, style});
}

struct OrderedStrand {
    std::uint64_t order;
    EdgeSegment edge;
};

struct CorridorStrands {
    AnchorRef exit, entry;
    std::vector<OrderedStrand> strands;
};

using CorridorKey = std::tuple<Vertex, AnchorPole, Vertex, AnchorPole>;

std::uint64_t StrandOrder(std::size_t item, RelationOrigin origin) {
    // Stable visual sampling spreads the distant strands across the input
    // order. Prefer authored links when a corridor needs to be thinned.
    auto bits = static_cast<std::uint64_t>(item) + 0x9e3779b97f4a7c15ull;
    bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ull;
    bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebull;
    return ((bits ^ (bits >> 31)) >> 1) | (std::uint64_t(origin != RelationOrigin::Authored) << 63);
}

struct PreparedBundles {
    std::vector<BundleStrand> strands;
    std::vector<BundleCorridor> ranges;
};

class BundleBuilder {
public:
    void Add(AnchorRoute route, std::uint64_t order, EdgeSegment edge) {
        // Both directions of a pole pair share the same sampled corridor.
        // The separately inspected relation retains its semantic direction.
        if (route.exit.source > route.entry.source) {
            std::swap(route.exit, route.entry);
            std::swap(edge.from, edge.to);
        }
        const CorridorKey key{route.exit.source, route.exit.pole, route.entry.source, route.entry.pole};
        auto& corridor = corridors_.try_emplace(key, route.exit, route.entry, std::vector<OrderedStrand>{}).first->second;
        corridor.strands.push_back({order, edge});
        ++count_;
    }

    PreparedBundles Prepare(const AnchorRouting& anchors, std::span<const Placement> layout) {
        PreparedBundles prepared;
        prepared.strands.reserve(count_);
        prepared.ranges.reserve(corridors_.size());
        for (auto& [key, corridor] : corridors_) {
            const auto exit = anchors.Point(corridor.exit).position;
            const auto entry = anchors.Point(corridor.entry).position;
            const auto radii = layout[corridor.exit.source].cluster.radius + layout[corridor.entry.source].cluster.radius;
            const auto delta = entry - exit;
            const auto length = glm::length(delta);
            const auto axis = length > 0.0 ? delta / length : pxVec3(0, 0, 1);
            const auto side = glm::normalize(glm::cross(axis, std::abs(axis.y) < 0.9 ? pxVec3(0, 1, 0) : pxVec3(1, 0, 0)));
            const auto up = glm::cross(side, axis);
            const auto spread = std::min({2.8, length * 0.09, radii * 0.05});
            prepared.ranges.push_back({pxVec3f(exit), pxVec3f(entry), static_cast<float>(std::max(52.0, radii * 0.78)),
                                       prepared.strands.size(), corridor.strands.size()});
            std::ranges::sort(corridor.strands, {}, &OrderedStrand::order);
            for (const auto& strand : corridor.strands) {
                const auto angle = (strand.order & 63u) * (2.0 * std::numbers::pi / 64.0);
                const auto radius = spread * (0.35 + 0.65 * ((strand.order >> 6) & 7u) / 7.0);
                const auto lane = radius * (side * std::cos(angle) + up * std::sin(angle));
                prepared.strands.push_back({strand.edge, pxVec3f(lane)});
            }
        }
        return prepared;
    }

private:
    std::map<CorridorKey, CorridorStrands> corridors_;
    std::size_t count_ = 0;
};
}  // namespace

struct SceneGeometry::Cache {
    Cache(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout, ScaleRenderTrace* trace,
          std::span<const pxVec3f> regionColors)
        : graph(graph), map(map), layout(layout), trace(trace), markers(graph.nodes.size()),
          volumeBatch(graph.nodes.size(), NoBatch),
          structuralBatch(graph.nodes.size(), NoBatch), importedBatch(graph.edges.size(), NoBatch),
          included(graph.edges.size(), true) {
        if (layout[graph.root].cluster.radius > 0.0) anchors.emplace(graph, layout);
        BuildBatches(regionColors);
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

    void RecordUpload(Kind kind, Clock::time_point start, std::size_t triangles, std::size_t bytes) const {
        if (!trace || !triangles) return;
        auto& elapsed = kind == Kind::Structural ? trace->hierarchyUploadMs :
            kind == Kind::Volume ? trace->markersUploadMs : trace->linksUploadMs;
        elapsed += Elapsed(start);
        trace->rebuiltTriangles += triangles;
        trace->uploadedBytes += bytes;
        ++trace->uploadedBatches;
    }

    void UploadVolume(const pixie::Mesh3D& mesh, pixie::MeshBuffer3D& buffer, std::size_t& triangles,
                      std::size_t& bytes) {
        const auto start = Clock::now();
        triangles = mesh.triangles.size();
        bytes = mesh.vertices.size() * sizeof(pixie::MeshVertex3D) + triangles * sizeof(pixie::Triangle3D);
        if (triangles && !buffer.Create(mesh)) throw std::runtime_error("Cannot upload a graph geometry batch");
        if (!triangles) buffer.Destroy();
        RecordUpload(Kind::Volume, start, triangles, bytes);
    }

    void UploadOutline(std::span<const EdgeSegment> segments, EdgeBuffer& buffer, std::size_t& triangles,
                       std::size_t& bytes) const {
        const auto start = Clock::now();
        buffer.Upload(segments);
        triangles = segments.size() * 2;
        bytes = segments.size() * sizeof(EdgeSegment);
        RecordUpload(Kind::Volume, start, triangles, bytes);
    }

    void BuildGeometry(Kind kind, std::span<const Route> routes, BatchBuffer& buffer, pxVec3f color) {
        const auto start = Clock::now();
        if (kind == Kind::Volume) {
            pixie::Mesh3D mesh;
            mesh.triangles.reserve(routes.size() * 96);
            mesh.vertices.reserve(routes.size() * 96 * 3);
            for (const auto& route : routes)
                Outline(mesh, layout[route.from].volume, graph.At(route.from).depth == 1 ? 0.10 : 0.035);
            if (trace) trace->markersBuildMs += Elapsed(start);
            UploadVolume(mesh, buffer.volume, buffer.triangles, buffer.bytes);
            return;
        }

        std::vector<EdgeSegment> segments;
        segments.reserve(routes.size());
        const auto structuralStyle = StructuralEdgeStyle();
        for (const auto& route : routes) {
            const auto from = pxVec3f(layout[route.from].position), to = pxVec3f(layout[route.to].position);
            if (kind == Kind::Structural) {
                segments.push_back({from, to, structuralStyle});
            } else if (!anchors || !anchors->BetweenSources(route.from, route.to)) {
                const auto edge = kind == Kind::Imported ? Imported(graph.edges[route.item]) : authored[route.item];
                Connection(segments, edge, layout[route.from], layout[route.to], anchors.has_value());
            }
        }
        if (trace) {
            auto& elapsed = kind == Kind::Structural ? trace->hierarchyBuildMs : trace->linksBuildMs;
            elapsed += Elapsed(start);
        }
        const auto upload = Clock::now();
        buffer.edges.Upload(segments);
        buffer.triangles = segments.size() * 2;
        buffer.bytes = segments.size() * sizeof(EdgeSegment);
        RecordUpload(kind, upload, buffer.triangles, buffer.bytes);
    }

    void BuildOriginal(Batch& batch) {
        std::vector<Route> routes;
        routes.reserve(batch.items.size());
        for (const auto item : batch.items) routes.push_back(OriginalRoute(batch.kind, item));
        BuildGeometry(batch.kind, routes, batch.original, batch.color);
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

    void BuildBatches(std::span<const pxVec3f> regionColors) {
        // Contiguous DFS ranges keep whole subtrees in the same batches.
        std::vector<Vertex> depthOrder;
        depthOrder.reserve(graph.nodes.size());
        const auto& sources = graph.At(graph.root).children;
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const auto color = SourceColor(i);
            std::vector<Vertex> volumes, pending{sources[i]};
            while (!pending.empty()) {
                const auto vertex = pending.back();
                pending.pop_back();
                const auto& node = graph.At(vertex);
                markers.Set(vertex, layout[vertex], regionColors.empty() ? color : regionColors[vertex], node);
                depthOrder.push_back(vertex);
                if (regionColors.empty() && node.depth <= 2 && !node.children.empty()) volumes.push_back(vertex);
                pending.insert(pending.end(), node.children.rbegin(), node.children.rend());
            }
            AddBatches(Kind::Volume, color * 0.39f, volumes, volumeBatch);
        }
        markers.Set(graph.root, layout[graph.root], {0.65f, 0.76f, 0.87f}, graph.At(graph.root));
        markers.Create();
        AddBatches(Kind::Structural, {}, depthOrder, structuralBatch);

        std::vector<std::size_t> tile(graph.nodes.size());
        for (std::size_t i = 0; i < depthOrder.size(); ++i) tile[depthOrder[i]] = (i + 1) / EdgeTileSize;
        std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> groups;
        for (std::size_t i = 0; i < graph.edges.size(); ++i) {
            const auto& edge = graph.edges[i];
            if (edge.type == "contains") continue;
            groups[std::minmax(tile[edge.from], tile[edge.to])].push_back(i);
        }
        for (const auto& [tiles, items] : groups) AddBatches(Kind::Imported, {}, items, importedBatch);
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
        const bool geometryChanged = std::exchange(batch.geometryChanged, false);
        if (geometryChanged) BuildOriginal(batch);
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
            if (batch.replacement.bytes) batch.replacement.Reset();
            if (!batch.replacementRoutes.empty()) std::vector<Route>{}.swap(batch.replacementRoutes);
        } else if (geometryChanged || routes != batch.replacementRoutes) {
            BuildGeometry(batch.kind, routes, batch.replacement, batch.color);
            batch.replacementRoutes = std::move(routes);
        }
    }

    void UpdateFoldBox(Vertex vertex, const SceneHierarchy& hierarchy) {
        const bool visible = hierarchy.Visible(vertex) && hierarchy.Collapsed(vertex);
        if (!visible) {
            folds.erase(vertex);
        } else if (const auto [entry, created] = folds.try_emplace(vertex); created) {
            const auto start = Clock::now();
            auto& box = entry->second;
            const auto& place = layout[vertex];
            if (place.cluster.radius > 0.0) {
                std::vector<EdgeSegment> segments;
                Outline(segments, place.cluster, {0.65f, 0.48f, 0.24f}, 0.85f);
                if (trace) trace->markersBuildMs += Elapsed(start);
                UploadOutline(segments, box.outline, box.triangles, box.bytes);
            } else {
                pixie::Mesh3D mesh;
                Outline(mesh, place.volume, 0.065);
                if (trace) trace->markersBuildMs += Elapsed(start);
                UploadVolume(mesh, box.mesh, box.triangles, box.bytes);
            }
        }
    }

    void UpdateVisibility(const SceneHierarchy& hierarchy) {
        markers.Update(hierarchy.Representatives(), trace);
        if (hierarchy.Revision() == revision + 1) {
            if (trace) trace->changedRepresentatives = hierarchy.Changes().size();
            for (const auto& [vertex, previous] : hierarchy.Changes()) {
                if ((previous == vertex) != hierarchy.Visible(vertex)) {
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
            batch.items = {i};
            BuildOriginal(batch);
            authoredIncident[edge.from].push_back(&batch);
            if (edge.to != edge.from) authoredIncident[edge.to].push_back(&batch);
            Mark(batch);
        }
        authoredChanged = true;
    }

    void CollectDraws(const SceneHierarchy& hierarchy) {
        volumeDraws.clear();
        outlineDraws.clear();
        edgeDraws.clear();
        std::size_t structural = 0, links = 0, sceneTriangles = 2 * markers.Visible(), linkTriangles = 0;
        std::size_t baseBytes = markers.BufferBytes(), partialBytes = 0, batchBytes = markers.CpuBytes();
        const auto routeStarted = Clock::now();
        BundleBuilder corridors;
        if (anchors) anchors->BeginUsage();
        const auto bundle = [&](Kind kind, Route route) {
            if (!anchors->BetweenSources(route.from, route.to)) return;
            const auto link = kind == Kind::Imported ? Imported(graph.edges[route.item]) : authored[route.item];
            const auto style = RelationEdgeStyle(link, EdgeLayer::Base);
            if (const auto routed = anchors->Resolve(route.from, route.to)) {
                anchors->Count(*routed);
                corridors.Add(*routed, StrandOrder(route.item, link.origin),
                    {pxVec3f(layout[route.from].position), pxVec3f(layout[route.to].position), style});
            }
        };
        const auto collect = [&](const Batch& batch) {
            baseBytes += batch.original.bytes;
            partialBytes += batch.replacement.bytes;
            batchBytes += sizeof(Batch) + batch.items.capacity() * sizeof(std::size_t) +
                batch.replacementRoutes.capacity() * sizeof(Route);
            if (!batch.visible) return;
            const auto& buffer = batch.mixed ? batch.replacement : batch.original;
            const auto items = batch.mixed ? batch.replacementRoutes.size() : batch.items.size();
            if (!buffer.edges.Empty()) edgeDraws.push_back(&buffer.edges);
            if (batch.kind == Kind::Imported || batch.kind == Kind::Authored) {
                links += items;
                linkTriangles += buffer.triangles;
                if (anchors && batch.mixed) {
                    for (const auto& route : batch.replacementRoutes) bundle(batch.kind, route);
                } else if (anchors) {
                    for (const auto item : batch.items) bundle(batch.kind, OriginalRoute(batch.kind, item));
                }
            } else {
                if (buffer.volume.IsValid()) volumeDraws.push_back(DrawMesh(buffer.volume, batch.color));
                if (batch.kind == Kind::Structural) structural += items;
                sceneTriangles += buffer.triangles;
            }
        };
        for (const auto& batch : batches) collect(batch);
        for (const auto& batch : authoredBatches) collect(batch);
        if (anchors) {
            auto prepared = corridors.Prepare(*anchors, layout);
            if (trace) trace->linksBuildMs += Elapsed(routeStarted);
            const auto upload = Clock::now();
            bundles.Upload(prepared.strands, std::move(prepared.ranges));
            const auto triangles = prepared.strands.size() * 2;
            const auto bytes = prepared.strands.size() * sizeof(BundleStrand);
            linkTriangles += triangles;
            baseBytes += bytes;
            batchBytes += bundles.CpuBytes();
            RecordUpload(Kind::Imported, upload, triangles, bytes);
        }
        for (const auto& [vertex, box] : folds) {
            if (!box.outline.Empty()) outlineDraws.push_back(&box.outline);
            else volumeDraws.push_back(DrawMesh(box.mesh, {0.65f, 0.48f, 0.24f}));
            sceneTriangles += box.triangles;
            partialBytes += box.bytes;
            batchBytes += sizeof(Vertex) + sizeof(FoldBox);
        }
        if (!trace) return;
        trace->markers = markers.Visible();
        trace->hierarchyEdges = structural;
        trace->semanticEdges = links;
        trace->sceneTriangles = sceneTriangles;
        trace->semanticTriangles = linkTriangles;
        trace->baseGeometryBytes = baseBytes;
        trace->partialGeometryBytes = partialBytes;
        trace->visibleBatches = volumeDraws.size() + outlineDraws.size() + edgeDraws.size() +
            bundles.Corridors().size() + (markers.Visible() != 0);
        trace->visibilityIndexBytes = hierarchy.IndexBytes();
        trace->cacheCpuBytes = batchBytes + (anchors ? anchors->CacheBytes() : 0) + (volumeBatch.capacity() +
            structuralBatch.capacity() + importedBatch.capacity()) * sizeof(std::size_t) + included.capacity() / 8 +
            volumeDraws.capacity() * sizeof(pixie::MeshDraw3D) +
            (outlineDraws.capacity() + edgeDraws.capacity()) * sizeof(EdgeBuffer*) +
            pending.capacity() * sizeof(Batch*) + authored.capacity() * sizeof(VisibleRelation);
        for (const auto& [vertex, adjacent] : authoredIncident)
            trace->cacheCpuBytes += sizeof(vertex) + sizeof(adjacent) + adjacent.capacity() * sizeof(Batch*);
    }

    void UpdateLayout(std::span<const Vertex> sources, const SceneHierarchy& hierarchy) {
        const auto invalidate = [&](Batch& batch) {
            batch.geometryChanged = true;
            Mark(batch);
        };
        std::vector<Vertex> vertices(sources.begin(), sources.end());
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const auto vertex = vertices[i];
            const auto& node = graph.At(vertex);
            markers.Move(vertex, layout[vertex].position);
            if (volumeBatch[vertex] != NoBatch) invalidate(batches[volumeBatch[vertex]]);
            if (structuralBatch[vertex] != NoBatch) invalidate(batches[structuralBatch[vertex]]);
            for (const auto edge : node.relations)
                if (importedBatch[edge] != NoBatch) invalidate(batches[importedBatch[edge]]);
            if (const auto found = authoredIncident.find(vertex); found != authoredIncident.end())
                for (auto* batch : found->second) invalidate(*batch);
            if (folds.erase(vertex)) UpdateFoldBox(vertex, hierarchy);
            vertices.insert(vertices.end(), node.children.begin(), node.children.end());
        }
        if (folds.erase(graph.root)) UpdateFoldBox(graph.root, hierarchy);
        markers.Update(hierarchy.Representatives(), trace, true);
    }

    void Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged,
                std::span<const Vertex> editedSources) {
        authoredChanged = false;
        const bool visibilityChanged = revision != hierarchy.Revision();
        const bool anchorsChanged = anchors && (visibilityChanged || !editedSources.empty()) &&
            anchors->Refresh(hierarchy);
        if (relationInputsChanged) UpdateRelations(manual);
        if (visibilityChanged) UpdateVisibility(hierarchy);
        if (!editedSources.empty()) UpdateLayout(editedSources, hierarchy);
        for (auto* batch : pending) Refresh(*batch, hierarchy);
        if (!pending.empty() || visibilityChanged || authoredChanged || anchorsChanged) {
            pending.clear();
            CollectDraws(hierarchy);
        }
    }

    const Graph& graph;
    const SemanticMap& map;
    std::span<const Placement> layout;
    ScaleRenderTrace* trace;
    VertexMarkers markers;
    std::optional<AnchorRouting> anchors;
    EdgeBundles bundles;
    std::deque<Batch> batches, authoredBatches;
    std::vector<std::size_t> volumeBatch, structuralBatch, importedBatch;
    std::vector<bool> included;
    RelationQuery query;
    std::vector<VisibleRelation> authored;
    std::unordered_map<Vertex, std::vector<Batch*>> authoredIncident;
    std::vector<Batch*> pending;
    std::map<Vertex, FoldBox> folds;
    std::vector<pixie::MeshDraw3D> volumeDraws;
    std::vector<const EdgeBuffer*> outlineDraws;
    std::vector<const EdgeBuffer*> edgeDraws;
    std::size_t revision = 0;
    bool authoredChanged = false;
};

SceneGeometry::SceneGeometry(const Graph& graph, const SemanticMap& map, std::span<const Placement> layout,
                             ScaleRenderTrace* trace, std::span<const pxVec3f> regionColors)
    : cache_(std::make_unique<Cache>(graph, map, layout, trace, regionColors)) {}

SceneGeometry::~SceneGeometry() = default;

void SceneGeometry::Update(const SceneHierarchy& hierarchy, const ManualEditor* manual, bool relationInputsChanged,
                           std::span<const Vertex> editedSources) {
    cache_->Update(hierarchy, manual, relationInputsChanged, editedSources);
}

std::span<const pixie::MeshDraw3D> SceneGeometry::VolumeDraws() const { return cache_->volumeDraws; }
std::span<const EdgeBuffer* const> SceneGeometry::OutlineDraws() const { return cache_->outlineDraws; }
std::span<const EdgeBuffer* const> SceneGeometry::EdgeDraws() const { return cache_->edgeDraws; }
const EdgeBundles& SceneGeometry::Bundles() const { return cache_->bundles; }
const AnchorRouting* SceneGeometry::Anchors() const { return cache_->anchors ? &*cache_->anchors : nullptr; }
void SceneGeometry::UpdateMarkerSelection(std::span<const std::uint32_t> roles) {
    cache_->markers.UpdateSelection(roles, cache_->trace);
}

void SceneGeometry::DrawMarkers(const pixie::View& view, Vertex selected) const { cache_->markers.Draw(view, selected); }

std::vector<AnchorRef> SceneGeometry::BuildIncident(Vertex selected, std::span<const VisibleRelation> relations,
                                                    const SceneHierarchy& hierarchy, EdgeBuffer& direct,
                                                    EdgeBundles& routed) const {
    const auto* anchors = Anchors();
    const auto layout = cache_->layout;
    BundleBuilder corridors;
    std::vector<EdgeSegment> segments;
    std::vector<AnchorRef> poles;
    if (selected == NoItem) {
        direct.Reset();
        routed.Upload({}, {});
        return poles;
    }
    segments.reserve(relations.size());
    const auto& node = cache_->graph.At(selected);
    const bool hasVisibleParent = node.parent && hierarchy.Visible(*node.parent);
    const auto visibleChildren = std::ranges::count_if(node.children, [&](Vertex child) { return hierarchy.Visible(child); });
    const auto treeStyle = IncidentStructuralEdgeStyle(static_cast<std::size_t>(visibleChildren) + hasVisibleParent);
    const auto treeEdge = [&](Vertex parent, Vertex child) {
        if (hierarchy.Visible(parent) && hierarchy.Visible(child))
            segments.push_back({pxVec3f(layout[parent].position), pxVec3f(layout[child].position), treeStyle});
    };
    if (node.parent) treeEdge(*node.parent, selected);
    for (auto child : node.children) treeEdge(selected, child);

    for (std::size_t i = 0; i < relations.size(); ++i) {
        const auto& relation = relations[i];
        const auto from = hierarchy.Representative(relation.from), to = hierarchy.Representative(relation.to);
        if (from == to && (relation.from != relation.to || relation.from != from)) continue;
        const auto& a = layout[from];
        const auto& b = layout[to];
        if (anchors && anchors->BetweenSources(from, to)) {
            if (const auto route = anchors->Resolve(from, to)) {
                corridors.Add(*route, StrandOrder(i, relation.origin), {pxVec3f(a.position), pxVec3f(b.position),
                    RelationEdgeStyle(relation, EdgeLayer::Incident)});
                poles.push_back(route->exit);
                poles.push_back(route->entry);
            }
        } else {
            Connection(segments, relation, a, b, anchors != nullptr, EdgeLayer::Incident);
        }
    }
    if (anchors) {
        auto prepared = corridors.Prepare(*anchors, layout);
        routed.Upload(prepared.strands, std::move(prepared.ranges));
    }
    direct.Upload(segments);
    std::ranges::sort(poles, {}, [](AnchorRef pole) { return std::pair{pole.source, pole.pole}; });
    const auto duplicates = std::ranges::unique(poles);
    poles.erase(duplicates.begin(), duplicates.end());
    return poles;
}
}  // namespace explorer
