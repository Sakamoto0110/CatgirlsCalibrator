#include "Renderer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>

using namespace explorer;
using Json = nlohmann::json;

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

Json Coordinates(pxVec3 point) {
    return {point.x, point.y, point.z};
}

std::array<pxVec3, 8> Corners(const Box& box) {
    std::array<pxVec3, 8> corners;
    for (int index = 0; index < 8; ++index)
        corners[index] = {index & 1 ? box.high.x : box.low.x, index & 2 ? box.high.y : box.low.y,
                          index & 4 ? box.high.z : box.low.z};
    return corners;
}

bool CrossesInterior(pxVec3 from, pxVec3 to, const Box& volume) {
    const auto direction = to - from;
    // Starting outside the box, a through-going segment enters through one
    // face. Probe between that face and the next plane intersected by the line.
    std::vector<double> planes{0.0, 1.0};
    for (int axis = 0; axis < 3; ++axis) {
        if (direction[axis] == 0.0) continue;
        for (const auto boundary : {volume.low[axis], volume.high[axis]}) {
            const auto time = (boundary - from[axis]) / direction[axis];
            if (time > 0.0 && time < 1.0) planes.push_back(time);
        }
    }
    std::ranges::sort(planes);
    for (std::size_t index = 1; index < planes.size(); ++index) {
        const auto point = from + direction * ((planes[index - 1] + planes[index]) * 0.5);
        if (glm::all(glm::greaterThan(point, volume.low)) && glm::all(glm::lessThan(point, volume.high)))
            return true;
    }
    return false;
}

bool CrossesInterior(pxVec3 from, pxVec3 to, const ClusterSphere& sphere) {
    const auto direction = to - from;
    const auto length = glm::dot(direction, direction);
    const auto middle = length ? glm::dot(sphere.center - from, direction) / length : 0.0;
    return glm::distance(from + direction * std::clamp(middle, 0.0, 1.0), sphere.center) < sphere.radius;
}

std::pair<double, double> ScreenWidth(const Navigation& nav, const ClusterSphere& sphere) {
    const auto towards = glm::normalize(nav.Pose().target - nav.Camera().Position());
    const auto transverse = glm::normalize(glm::cross(towards, pxVec3(0, 1, 0)));
    const auto relative = sphere.center - nav.Camera().Position();
    const auto depth = glm::dot(relative, towards), x = glm::dot(relative, transverse);
    const auto square = depth * depth - sphere.radius * sphere.radius;
    const auto tangent = sphere.radius * std::sqrt(x * x + square);
    return {(x * depth - tangent) / square, (x * depth + tangent) / square};
}

Json Measure(const Graph& graph, const std::vector<Placement>& layout, const std::vector<Vertex>& sourceOf,
             const pixie::Camera3D& camera, bool inspect) {
    const auto project = [&](pxVec3 point) {
        const auto projected = camera.WorldToScreen(point);
        Check(projected.has_value(), "A source box or link is behind the camera");
        return Json{projected->pixel.x, projected->pixel.y};
    };
    Json result = {{"sources", Json::object()}, {"pairs", Json::object()}, {"crossings3D", 0}};
    const auto& roots = graph.At(graph.root).children;
    for (const auto root : roots) {
        const auto& volume = layout[root].volume;
        auto& entry = result["sources"][graph.At(root).source];
        entry["min"] = Coordinates(volume.low);
        entry["max"] = Coordinates(volume.high);
        if (layout[root].cluster.radius > 0.0) {
            entry["sphereCenter"] = Coordinates(layout[root].cluster.center);
            entry["sphereRadius"] = layout[root].cluster.radius;
        }
        if (inspect) {
            for (const auto corner : Corners(volume)) entry["pixels"].push_back(project(corner));
        }
    }
    unsigned total = 0;
    for (const auto& edge : graph.edges) {
        const auto from = sourceOf[edge.from], to = sourceOf[edge.to];
        if (edge.type == "contains" || from == to || from == graph.root || to == graph.root) continue;
        const auto a = layout[edge.from].position, b = layout[edge.to].position;
        const auto& fromName = graph.At(from).source;
        const auto& toName = graph.At(to).source;
        const auto key = std::min(fromName, toName) + " / " + std::max(fromName, toName);
        auto& pair = result["pairs"][key];
        if (pair.is_null()) pair = {{"edges", 0u}, {"length3D", 0.0}, {"crossings3D", Json::object()}};
        pair["edges"] = pair["edges"].get<unsigned>() + 1;
        pair["length3D"] = pair["length3D"].get<double>() + glm::distance(a, b);
        for (const auto root : roots) {
            if (root == from || root == to) continue;
            const auto& place = layout[root];
            const auto crosses = place.cluster.radius > 0.0
                ? CrossesInterior(a, b, place.cluster) : CrossesInterior(a, b, place.volume);
            if (!crosses) continue;
            auto& count = pair["crossings3D"][graph.At(root).source];
            count = count.is_null() ? 1u : count.get<unsigned>() + 1;
            ++total;
        }
        if (inspect) pair["segments"].push_back({project(a), project(b)});
    }
    result["crossings3D"] = total;
    result["camera"] = Coordinates(camera.Position());
    return result;
}

struct SphereAudit {
    double minimum = std::numeric_limits<double>::infinity();
    std::size_t intersections = 0;
};

SphereAudit AuditSpheres(const std::vector<Placement>& layout, bool uploaded) {
    auto positions = layout;
    if (uploaded) {
        for (auto& place : positions) {
            place.position = pxVec3(pxVec3f(place.position));
            place.radius = static_cast<float>(place.radius);
        }
    }
    SphereAudit audit;
    for (Vertex a = 0; a < positions.size(); ++a) {
        for (Vertex b = a + 1; b < positions.size(); ++b) {
            const auto gap = glm::distance(positions[a].position, positions[b].position) -
                (positions[a].radius + positions[b].radius);
            audit.minimum = std::min(audit.minimum, gap);
            audit.intersections += gap < 0.0;
        }
    }
    return audit;
}

void ValidatePresentation(const Graph& graph, pixie::FramebufferSize inspectViewport, bool inspect) {
    const auto reference = Arrange(graph);
    ValidateLayout(graph, reference);
    const auto connected = ArrangeConnected(graph, inspectViewport, OverviewTopInset, OverviewBottomInset);
    const auto repeat = ArrangeConnected(graph, inspectViewport, OverviewTopInset, OverviewBottomInset);

    std::vector<Vertex> sourceOf(graph.nodes.size(), graph.root);
    for (const auto root : graph.At(graph.root).children) {
        std::vector<Vertex> subtree{root};
        for (std::size_t index = 0; index < subtree.size(); ++index) {
            const auto vertex = subtree[index];
            const auto& children = graph.At(vertex).children;
            subtree.insert(subtree.end(), children.begin(), children.end());
            sourceOf[vertex] = root;
        }
    }

    double deepestParentOffset = 0.0;
    for (Vertex vertex = 0; vertex < connected.size(); ++vertex) {
        const auto& place = connected[vertex];
        const auto& sphere = place.cluster;
        const auto& same = repeat[vertex];
        Check(pixie::IsFinite3D(place.position) && pixie::IsFinite3D(sphere.center) &&
              std::isfinite(sphere.radius) && sphere.radius > 0.0, "Invalid cluster sphere");
        Check(place.radius == reference[vertex].radius && place.aggregation == reference[vertex].aggregation,
              "Packing changed a marker radius");
        Check(place.position == same.position && sphere.center == same.cluster.center &&
              sphere.radius == same.cluster.radius, "Connected arrangement is nondeterministic");
        const auto offset = glm::distance(place.position, sphere.center);
        Check(offset + place.radius <= sphere.radius + 1e-9, "A marker is outside its cluster sphere");
        if (!graph.At(vertex).children.empty())
            deepestParentOffset = std::max(deepestParentOffset, offset / sphere.radius);
        const auto& children = graph.At(vertex).children;
        for (std::size_t i = 0; i < children.size(); ++i) {
            const auto& a = connected[children[i]].cluster;
            Check(glm::distance(sphere.center, a.center) + a.radius <= sphere.radius + 1e-9,
                  "Parent cluster does not enclose a child cluster");
            if (vertex == graph.root)
                for (std::size_t j = i + 1; j < children.size(); ++j) {
                    const auto& b = connected[children[j]].cluster;
                    Check(glm::distance(a.center, b.center) >= a.radius + b.radius - 1e-9,
                          "Source cluster spheres interpenetrate");
                }
        }
    }
    const auto remaining = AuditSpheres(connected, false);
    const auto uploaded = AuditSpheres(connected, true);
    Check(remaining.intersections == 0 && uploaded.intersections == 0,
          "Connected markers still interpenetrate in model or uploaded coordinates");

    Navigation camera(connected[graph.root].volume, OverviewTopInset, OverviewBottomInset);
    for (const auto viewport : {pixie::FramebufferSize{231, 320}, pixie::FramebufferSize{1042, 785}, inspectViewport}) {
        camera.Update(viewport);
        const auto overview = camera.Pose();
        for (const auto root : graph.At(graph.root).children) {
            for (const auto point : Corners(connected[root].volume)) {
                const auto pixel = camera.Camera().WorldToScreen(point);
                Check(pixel && pixel->pixel.x > 0 && pixel->pixel.x < viewport.width &&
                      pixel->pixel.y > GraphHeaderHeight && pixel->pixel.y < viewport.height - GraphFooterHeight,
                      "A source volume is clipped or covered in the initial projection");
            }
            camera.Focus(connected[root]);
            camera.Update(viewport);
            for (const auto point : Corners(connected[root].cluster.Bounds())) {
                const auto pixel = camera.Camera().WorldToScreen(point);
                Check(pixel && pixel->pixel.x > 0 && pixel->pixel.x < viewport.width &&
                      pixel->pixel.y > GraphHeaderHeight && pixel->pixel.y < viewport.height - GraphFooterHeight,
                      "Focus clipped a source envelope");
            }
            camera.Reset();
            camera.Update(viewport);
            Check(overview == camera.Pose(), "Home did not restore the fitted overview");
        }
    }

    Navigation historical;
    historical.Update(inspectViewport);
    const auto span = [&](const char* id) { return ScreenWidth(camera, connected[graph.ids.at(id)].cluster); };
    const auto prefabs = span("prefabs#"), catalog = span("catalog#"), outfits = span("outfits#");
    const auto gapCenter = std::midpoint(prefabs.second, catalog.first);
    const auto alignmentError = std::abs(std::midpoint(outfits.first, outfits.second) - gapCenter);
    Check(prefabs.second < catalog.first && alignmentError < 0.004,
          "Outfits is not centered under the projected Prefabs and Catalog gap");
    const auto before = Measure(graph, reference, sourceOf, historical.Camera(), inspect);
    const auto after = Measure(graph, connected, sourceOf, camera.Camera(), inspect);
    Check(before.at("crossings3D").get<unsigned>() > 0 && after.at("crossings3D") == 0,
          "The connected arrangement does not clear unrelated source volumes");

    Json occupancy = Json::object();
    for (const auto root : graph.At(graph.root).children) {
        const auto& sphere = connected[root].cluster;
        std::array<std::size_t, 3> bands{};
        pxVec3 squared{0.0};
        for (Vertex vertex = 0; vertex < connected.size(); ++vertex) {
            if (sourceOf[vertex] != root) continue;
            const auto delta = (connected[vertex].position - sphere.center) / sphere.radius;
            const auto distance = glm::length(delta);
            ++bands[distance < 0.33 ? 0 : distance < 0.66 ? 1 : 2];
            squared += delta * delta;
        }
        Check(bands.front() > 0 && bands[1] > 0 && bands.back() > 0 &&
              std::min({squared.x, squared.y, squared.z}) > 0.24 * std::max({squared.x, squared.y, squared.z}),
              "A source has no interior, no outer branches, or a flattened distribution");
        occupancy[graph.At(root).source] = {{"radialBands", bands}, {"axialSecondMoments", Coordinates(squared)}};
    }
    if (inspect) {
        Json report = {{"viewport", {inspectViewport.width, inspectViewport.height}},
                       {"reference", before}, {"connected", after}, {"occupancy", occupancy},
                       {"outfitsAlignmentErrorSlope", alignmentError}, {"largestParentOffsetFraction", deepestParentOffset}};
        report["allSpherePairs"] = {{"count", connected.size() * (connected.size() - 1) / 2},
            {"intersections", remaining.intersections}, {"minimumClearance", remaining.minimum},
            {"uploadedIntersections", uploaded.intersections}, {"uploadedMinimumClearance", uploaded.minimum}};
        Json markers = Json::array();
        for (Vertex vertex = 0; vertex < connected.size(); ++vertex) {
            const auto& place = connected[vertex];
            markers.push_back({{"id", graph.At(vertex).id}, {"source", graph.At(vertex).source},
                {"position", Coordinates(place.position)}, {"low", Coordinates(place.volume.low)},
                {"high", Coordinates(place.volume.high)}, {"radius", place.radius},
                {"clusterCenter", Coordinates(place.cluster.center)}, {"clusterRadius", place.cluster.radius}});
        }
        report["markers"] = std::move(markers);
        std::cout << report.dump() << '\n';
    }
}
}

int main(int argc, char** argv) {
    try {
        Check(argc == 2 || argc == 4, "Pass the graph path and optionally the evidence viewport width and height");
        const auto graph = Graph::Load(argv[1]);
        const auto viewport = argc == 4 ? pixie::FramebufferSize{std::stoi(argv[2]), std::stoi(argv[3])}
                                        : pixie::FramebufferSize{994, 900};
        ValidatePresentation(graph, viewport, argc == 4);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
