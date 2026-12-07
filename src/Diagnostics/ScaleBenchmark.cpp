#include "ScaleBenchmark.hpp"
#include "Interaction.hpp"

#include <pixie/render/gl/Gl.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>

namespace explorer {
namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

double Elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

Json Percentiles(std::vector<double> values) {
    std::ranges::sort(values);
    const auto rank = [&](double q) {
        return values.at(static_cast<std::size_t>(std::ceil(q * values.size())) - 1);
    };
    return {{"samples", values.size()}, {"p50", rank(0.50)}, {"p95", rank(0.95)}, {"p99", rank(0.99)}};
}

class Samples {
public:
    void Add(const std::string& label, double ms) { values_[label].push_back(ms); }
    Json Report() const {
        auto report = Json::object();
        for (const auto& [label, observations] : values_) report[label] = Percentiles(observations);
        return report;
    }
private:
    std::map<std::string, std::vector<double>> values_;
};

Vertex Branch(const Graph& graph) {
    const auto test = graph.ids.find("scale_fixture#/k:regions/k:region-00");
    return test == graph.ids.end() ? graph.ids.at("catalog#/k:vars") : test->second;
}

Json Trace(const ScaleRenderTrace& trace) {
    return {{"markers", trace.markers}, {"hierarchyEdges", trace.hierarchyEdges},
            {"semanticEdges", trace.semanticEdges}, {"sceneTriangles", trace.sceneTriangles},
            {"semanticTriangles", trace.semanticTriangles}, {"layoutMs", trace.layoutMs},
            {"markersBuildMs", trace.markersBuildMs}, {"markersUploadMs", trace.markersUploadMs},
            {"hierarchyBuildMs", trace.hierarchyBuildMs}, {"hierarchyUploadMs", trace.hierarchyUploadMs},
            {"linksFilterMs", trace.linksFilterMs}, {"linksBuildMs", trace.linksBuildMs},
            {"linksUploadMs", trace.linksUploadMs}, {"prepareMs", trace.prepareMs},
            {"rebuiltTriangles", trace.rebuiltTriangles}, {"uploadedBytes", trace.uploadedBytes},
            {"uploadedBatches", trace.uploadedBatches}, {"visitedBatches", trace.visitedBatches},
            {"changedRepresentatives", trace.changedRepresentatives}, {"cacheCpuBytes", trace.cacheCpuBytes},
            {"visibilityIndexBytes", trace.visibilityIndexBytes}, {"baseGeometryBytes", trace.baseGeometryBytes},
            {"partialGeometryBytes", trace.partialGeometryBytes}, {"visibleBatches", trace.visibleBatches},
            {"submit3dMs", trace.submit3dMs}, {"submitUiMs", trace.submitUiMs}};
}

void CheckSceneCounts(const Graph& graph, const SceneHierarchy& hierarchy, const ScaleRenderTrace& trace) {
    std::size_t vertices = 0, structural = 0, semantic = 0;
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        if (hierarchy.Visible(vertex)) ++vertices;
    }
    for (const auto& edge : graph.edges) {
        if (edge.type == "contains") {
            structural += hierarchy.Visible(edge.to);
            continue;
        }
        const auto from = hierarchy.Representative(edge.from), to = hierarchy.Representative(edge.to);
        semantic += from != to || (edge.from == edge.to && edge.from == from);
    }
    if (trace.markers != vertices || trace.hierarchyEdges != structural || trace.semanticEdges != semantic)
        throw std::runtime_error("Incremental graph geometry differs from the canonical visibility rules");
}

constexpr std::size_t DisplayBudget = 768;
constexpr int WarmupFrames = 5;
constexpr int TimedFrames = 100;
}  // namespace

void BenchmarkModel(const Graph& graph, const SemanticMap& map, const LinkOverlay& overlay, Json& report) {
    const auto start = Clock::now();
    const auto layout = Arrange(graph);
    report["layoutMs"] = Elapsed(start);
    const auto validate = Clock::now();
    ValidateLayout(graph, layout);
    report["validateLayoutMs"] = Elapsed(validate);
    Navigation navigation;
    navigation.Update({1024, 768});
    const auto origin = navigation.Camera().Position();
    Samples timing;
    std::size_t hits = 0;
    for (std::size_t i = 0; i < 100; ++i) {
        const auto vertex = (i * 739 + 37) % layout.size();
        const pixie::Ray3D ray{origin, glm::normalize(layout[vertex].position - origin)};
        const auto pick = Clock::now();
        const auto result = Pick(layout, ray);
        timing.Add("pickMs", Elapsed(pick));
        hits += result.has_value();
    }
    if (!hits) throw std::runtime_error("The headless picker did not intersect any graph markers");
    report["pickHits"] = hits;

    const auto hub = std::ranges::max_element(graph.nodes, {}, [](const Node& node) { return node.relations.size(); });
    const Vertex hubIndex = static_cast<Vertex>(hub - graph.nodes.begin());
    report["hub"] = {{"id", hub->id}, {"incident", hub->relations.size()}};
    for (const auto depth : {1u, 2u, 4u}) {
        RelationQuery query;
        query.depth = depth;
        for (const auto budget : {DisplayBudget, std::numeric_limits<std::size_t>::max()}) {
            Samples hops;
            Neighborhood result;
            for (int i = 0; i < 10; ++i) {
                const auto traverse = Clock::now();
                result = Explore(graph, map, overlay, hubIndex, query, budget);
                hops.Add("ms", Elapsed(traverse));
            }
            report["neighborhoods"].push_back({{"depth", depth}, {"bounded", budget == DisplayBudget},
                {"edges", result.edges.size()}, {"vertices", result.vertices.size()}, {"truncated", result.truncated},
                {"timings", hops.Report()}});
        }
    }
    const auto branch = Branch(graph);
    SceneHierarchy hierarchy;
    std::size_t hidden = 0;
    for (int i = 0; i < 20; ++i) {
        auto at = Clock::now();
        hierarchy.Toggle(graph, branch);
        timing.Add("collapseMs", Elapsed(at));
        hidden = hierarchy.HiddenDescendants(branch);
        at = Clock::now();
        hierarchy.Toggle(graph, branch);
        timing.Add("expandMs", Elapsed(at));
    }
    report["branch"] = {{"id", graph.At(branch).id}, {"hiddenDescendants", hidden}};
    report["timing"] = timing.Report();
}

void BenchmarkGraphics(const Graph& graph, const SemanticMap& map, LinkOverlay& overlay,
                       pixie::Window& window, Renderer& renderer, ScaleRenderTrace& trace, Json& report) {
    const auto size = window.GetFramebufferSize();
    const pixie::FramebufferSize viewport{size.width - PanelWidth(size.width), size.height};
    report["framebuffer"] = {size.width, size.height};
    report["graphViewport"] = {viewport.width, viewport.height};
    report["constructorGeometry"] = Trace(trace);
    auto camera = renderer.MakeNavigation();
    camera.Update(viewport);
    SemanticBrowser browser;
    ManualEditor editor(overlay, graph);
    const auto draw = [&] { renderer.Draw(camera, browser, size, &editor); };
    const auto present = [&] { window.Present(); window.PollEvents(); };
    const auto frame = [&] { draw(); glFinish(); present(); };
    const auto first = Clock::now();
    frame();
    report["firstPresentMs"] = Elapsed(first);
    report["initialGeometry"] = Trace(trace);
    if (trace.markers != graph.nodes.size() || trace.hierarchyEdges + 1 != graph.nodes.size() ||
        trace.semanticEdges != graph.edges.size() - trace.hierarchyEdges)
        throw std::runtime_error("The fully open scene does not submit the entire graph");
    std::cout << "Full scene visible: " << trace.markers << " vertices, "
              << trace.hierarchyEdges + trace.semanticEdges << " edges" << std::endl;

    GLuint timer = 0;
    GLint timerBits = 0;
    glGetQueryiv(GL_TIME_ELAPSED, GL_QUERY_COUNTER_BITS, &timerBits);
    if (timerBits > 0) glGenQueries(1, &timer);
    report["glTimerBits"] = timerBits;
    const auto sweep = [&](bool raster) {
        if (!raster) glEnable(GL_RASTERIZER_DISCARD);
        Samples timing;
        for (int i = 0; i < WarmupFrames + TimedFrames; ++i) {
            const auto start = Clock::now();
            if (timer) glBeginQuery(GL_TIME_ELAPSED, timer);
            draw();
            if (timer) glEndQuery(GL_TIME_ELAPSED);
            const auto wait = Clock::now();
            glFinish();
            const auto swap = Clock::now();
            window.Present();
            const auto wall = Elapsed(start);
            const auto swapMs = Elapsed(swap);
            if (i >= WarmupFrames) {
                timing.Add("frameMs", wall);
                timing.Add("cpuSubmit3dMs", trace.submit3dMs);
                timing.Add("cpuSubmitUiMs", trace.submitUiMs);
                timing.Add("finishWaitMs", std::chrono::duration<double, std::milli>(swap - wait).count());
                timing.Add("swapMs", swapMs);
                if (timer) {
                    GLuint64 nanoseconds = 0;
                    glGetQueryObjectui64v(timer, GL_QUERY_RESULT, &nanoseconds);
                    timing.Add("glElapsedMs", static_cast<double>(nanoseconds) / 1e6);
                }
            }
            window.PollEvents();
        }
        if (!raster) glDisable(GL_RASTERIZER_DISCARD);
        return timing.Report();
    };
    report["steadyFullScene"] = sweep(true);
    std::cout << "Full-scene frames sampled" << std::endl;
    report["discardDiagnostic"] = sweep(false);
    if (timer) glDeleteQueries(1, &timer);
    frame();

    const bool synthetic = graph.ids.contains("scale_fixture#");
    std::optional<pxPoint> point;
    Vertex target = NoItem;
    const auto probe = [&] {
        for (std::size_t i = 0, attempted = 0; i < graph.nodes.size() && attempted < 96; ++i) {
            const auto vertex = ((i + 1) * 739) % graph.nodes.size();
            const auto& node = graph.At(vertex);
            if (node.relations.empty() || node.depth < 3 || (synthetic && node.source != "scale_fixture")) continue;
            ++attempted;
            camera.Focus(renderer.Place(vertex));
            camera.Zoom(5.0);
            camera.Update(viewport);
            const auto projected = camera.Camera().WorldToScreen(renderer.Place(vertex).position);
            if (!projected) continue;
            const pxPoint pixel{std::round(projected->pixel.x), std::round(projected->pixel.y)};
            if (pixel.x < 0 || pixel.x >= viewport.width || pixel.y < GraphHeaderHeight ||
                pixel.y >= size.height - GraphFooterHeight) continue;
            const auto ray = camera.Camera().ScreenRay(pixel);
            if (ray && renderer.PickVertex(*ray, browser.Hierarchy()) == vertex) {
                point = pixel;
                target = vertex;
                return;
            }
        }
    };
    probe();
    const auto pickPose = camera.Pose();
    pixie::Input input;
    const auto apply = [&] { ApplyInput(graph, map, renderer, camera, browser, input, size, 0.0, &editor); };
    if (point) {
        frame();
        if (renderer.Target(*point)) throw std::runtime_error("A control covered the viewport picking point");
        const auto ray = camera.Camera().ScreenRay(*point).value();
        Samples timing;
        for (int i = 0; i < 30; ++i) {
            const auto start = Clock::now();
            if (renderer.PickVertex(ray, browser.Hierarchy()) != target)
                throw std::runtime_error("The viewport picker did not return the canonical vertex");
            timing.Add("pickMs", Elapsed(start));
        }
        for (int i = 0; i < 5; ++i) {
            browser.Apply(map, graph, {ActionKind::Overview});
            frame();
            input.SyncCursor(*point);
            input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
            const auto pose = camera.Pose();
            const auto start = Clock::now();
            apply();
            const auto update = Elapsed(start);
            input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
            input.EndUpdate();
            frame();
            timing.Add("clickToPresentMs", Elapsed(start));
            timing.Add("inputAndPickMs", update);
            timing.Add("scenePrepareMs", trace.prepareMs);
            timing.Add("linkFilterMs", trace.linksFilterMs);
            if (browser.View().node != target || camera.Pose() != pose)
                throw std::runtime_error("Viewport selection changed pose or picked a different vertex");
        }
        const auto index = graph.At(target).relations.front();
        const auto& relation = graph.edges[index];
        const auto destination = target == relation.from ? relation.to : relation.from;
        browser.Apply(map, graph, {ActionKind::Relation, index}, &camera);
        frame();
        const auto sourcePose = camera.Pose();
        const auto key = [&](pixie::Key value) {
            input.SetKey(static_cast<int>(value), true);
            input.SetKey(static_cast<int>(value), false);
            apply();
            input.EndUpdate();
            frame();
        };
        key(pixie::Key::T);
        if (browser.View().node != destination) throw std::runtime_error("The scene relation could not be followed");
        key(pixie::Key::Backspace);
        if (browser.View().node != target || camera.Pose() != sourcePose)
            throw std::runtime_error("The scene relation could not restore its source and camera");
        report["selection"] = {{"pickedId", graph.At(target).id}, {"followedId", graph.At(destination).id},
            {"followType", relation.type}, {"returnedToSource", true}, {"timing", timing.Report()}};
    } else report["selection"] = {{"returnedToSource", false}, {"reason", "No unoccluded test vertex in bounded focus probe"}};

    camera.Reset();
    camera.Update(viewport);
    const auto branch = Branch(graph);
    Samples folding;
    for (int i = 0; i < 3; ++i) {
        for (const auto action : {"collapse", "expand"}) {
            const auto start = Clock::now();
            browser.Apply(map, graph, {ActionKind::ToggleBranch, branch});
            const auto model = Elapsed(start);
            frame();
            auto& stage = report["foldFrames"].emplace_back(Trace(trace));
            stage["action"] = action;
            stage["hiddenDescendants"] = browser.Hierarchy().HiddenDescendants(branch);
            folding.Add(std::string(action) + "ToPresentMs", Elapsed(start));
            folding.Add(std::string(action) + "ModelMs", model);
        }
    }
    if (trace.markers != graph.nodes.size()) throw std::runtime_error("Expanding did not restore every marker");
    report["folding"] = {{"branchId", graph.At(branch).id}, {"timing", folding.Report()}};

    const auto& children = graph.At(branch).children;
    const auto inner = std::ranges::find_if(children, [&](Vertex child) { return !graph.At(child).children.empty(); });
    if (inner == children.end()) throw std::runtime_error("No nested branch in the scale fixture");
    const auto toggleAndValidate = [&](Vertex vertex) {
        browser.Apply(map, graph, {ActionKind::ToggleBranch, vertex});
        frame();
        CheckSceneCounts(graph, browser.Hierarchy(), trace);
    };
    toggleAndValidate(*inner);
    toggleAndValidate(branch);
    const auto& hierarchy = browser.Hierarchy();
    const auto cross = std::ranges::find_if(graph.edges, [&](const Edge& edge) {
        return edge.type != "contains" && hierarchy.Visible(edge.from) != hierarchy.Visible(edge.to) &&
            hierarchy.Representative(edge.from) != hierarchy.Representative(edge.to);
    });
    if (cross == graph.edges.end()) throw std::runtime_error("No cross-branch relation with a folded endpoint");
    const auto source = hierarchy.Visible(cross->from) ? cross->from : cross->to;
    const auto destination = source == cross->from ? cross->to : cross->from;
    browser.Apply(map, graph, {ActionKind::Select, source}, &camera);
    browser.Apply(map, graph, {ActionKind::Relation, static_cast<std::size_t>(cross - graph.edges.begin())}, &camera);
    frame();
    if (renderer.FollowTarget(browser) != destination || hierarchy.Visible(destination))
        throw std::runtime_error("The folded edge lost its canonical destination");
    input.SetKey(static_cast<int>(pixie::Key::T), true);
    input.SetKey(static_cast<int>(pixie::Key::T), false);
    apply();
    input.EndUpdate();
    frame();
    if (!hierarchy.Visible(destination) || browser.View().node != destination)
        throw std::runtime_error("Following did not reveal the folded canonical endpoint");
    CheckSceneCounts(graph, hierarchy, trace);
    browser.Apply(map, graph, {ActionKind::Back}, &camera);
    frame();
    if (hierarchy.Visible(destination) || !hierarchy.Collapsed(branch) || !hierarchy.Collapsed(*inner))
        throw std::runtime_error("Returning did not restore the nested folds");
    CheckSceneCounts(graph, hierarchy, trace);
    toggleAndValidate(branch);
    if (!hierarchy.Collapsed(*inner)) throw std::runtime_error("The inner fold was lost on expanding its parent");
    toggleAndValidate(*inner);

    if (!point) throw std::runtime_error("No canonical picking point for the visibility round trip");
    camera.Restore(pickPose);
    camera.Update(viewport);
    browser.Apply(map, graph, {ActionKind::Overview});
    frame();
    input.SyncCursor(*point);
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), true);
    apply();
    input.SetMouseButton(static_cast<int>(pixie::MouseButton::Left), false);
    input.EndUpdate();
    frame();
    if (browser.View().node != target) throw std::runtime_error("Picking changed after the visibility round trip");
    report["visibilityRoundTrip"] = {{"nestedFold", graph.At(*inner).id}, {"crossSource", graph.At(source).id},
        {"crossDestination", graph.At(destination).id}, {"pickedAfterExpansion", graph.At(target).id}};
}
}  // namespace explorer
