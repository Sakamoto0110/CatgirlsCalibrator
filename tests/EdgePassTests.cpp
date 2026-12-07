#include "EdgePass.hpp"
#include "VertexMarkers.hpp"

#include <pixie/platform/Window.hpp>
#include <pixie/render/gl/GlLoader.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace explorer;

void Require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

struct Frame {
    pixie::FramebufferSize size;
    pxMat4 projection;

    pxVec3f Point(double x, double y, double depth) const {
        const auto nx = 2 * (x + 0.5) / size.width - 1;
        const auto ny = 2 * (y + 0.5) / size.height - 1;
        return pxVec3f(nx * depth / projection[0][0], ny * depth / projection[1][1], -depth);
    }

    void Clear() const {
        glViewport(0, 0, size.width, size.height);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    pixie::View View() const { return {pxMat4(1.0), projection, size}; }
};

using Pixel = std::array<unsigned char, 4>;
Pixel Read(int x, int y) {
    Pixel pixel{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    return pixel;
}

int Strength(int x, int y) {
    const auto sample = Read(x, y);
    return *std::max_element(sample.begin(), sample.begin() + 3);
}

int Probe(const pixie::View& view, pxVec3f point) {
    const auto clip = view.ViewProjection() * glm::dvec4(pxVec3(point), 1.0);
    Require(clip.w > 0, "Expected a visible fixture point");
    const auto size = view.Viewport();
    const int x = static_cast<int>(std::floor((clip.x / clip.w + 1.0) * size.width / 2.0));
    const int y = static_cast<int>(std::floor((clip.y / clip.w + 1.0) * size.height / 2.0));
    Require(x >= 2 && x < size.width - 2 && y >= 2 && y < size.height - 2, "Fixture point left the viewport");
    int peak = 0;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            peak = std::max(peak, Strength(x + dx, y + dy));
    return peak;
}

void Save(const Frame& frame, const char* path) {
    const auto size = frame.size;
    std::vector<Pixel> pixels(static_cast<std::size_t>(size.width) * size.height);
    glReadPixels(0, 0, size.width, size.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    std::ofstream file(path, std::ios::binary);
    file << "P6\n" << size.width << ' ' << size.height << "\n255\n";
    for (int y = size.height - 1; y >= 0; --y)
        for (int x = 0; x < size.width; ++x)
            file.write(reinterpret_cast<const char*>(pixels[y * size.width + x].data()), 3);
    Require(static_cast<bool>(file), "Cannot write the edge fixture capture");
}

double MaxScreenTurn(std::span<const pxVec2> centerline) {
    double turn = 0.0;
    for (std::size_t i = 2; i < centerline.size(); ++i) {
        const auto incoming = glm::normalize(centerline[i - 1] - centerline[i - 2]);
        const auto outgoing = glm::normalize(centerline[i] - centerline[i - 1]);
        turn = std::max(turn, glm::degrees(std::acos(std::clamp(glm::dot(incoming, outgoing), -1.0, 1.0))));
    }
    return turn;
}

void InspectTerminalFans(const Frame& frame, const EdgePass& pass, const std::string& prefix, bool strict) {
    struct Fixture {
        std::string_view name, type;
        int exitX, exitY, endX, endY;
        double startDepth, exitDepth, entryDepth, endDepth;
    };
    const std::array fixtures{
        Fixture{"green", "compatible", 114, 164, 409, 308, 28, 28, 28, 28},
        Fixture{"yellow", "co-occurrence", 125, 170, 434, 315, 55, 46, 25, 32}
    };
    constexpr int entryX = 625;
    const EdgeBuffer empty;
    EdgeBundles bundles;
    for (const auto& fixture : fixtures) {
        const auto appearance = RelationEdgeStyle({0, 1, fixture.type, RelationOrigin::Explicit, false, {}},
                                                   EdgeLayer::Highlight);
        const BundleStrand strand{{frame.Point(55, 83, fixture.startDepth),
                                     frame.Point(fixture.endX, fixture.endY, fixture.endDepth), appearance},
                                    {0, 0, 0}};
        const BundleCorridor corridor{frame.Point(fixture.exitX, fixture.exitY, fixture.exitDepth),
            frame.Point(entryX, fixture.exitY, fixture.entryDepth), 52, 0, 1};
        bundles.Upload(std::span(&strand, 1), {corridor});
        frame.Clear();
        pass.Draw(frame.View(), {}, empty, empty, {}, nullptr, bundles.Draws());
        Require(Probe(frame.View(), corridor.exit) > 5 && Probe(frame.View(), corridor.entry) > 5,
                "The difficult terminal curve missed a pole");
        Save(frame, (prefix + "-" + std::string(fixture.name) + ".ppm").c_str());

        // Recover the centerline from RGB coverage after the entry pole. The
        // horizontal bridge is below these rows in the controlled fixture.
        const pxVec2 start(entryX, fixture.exitY), end(fixture.endX, fixture.endY);
        const auto chord = glm::normalize(end - start);
        std::vector<pxVec2> centerline{start};
        std::vector<Pixel> row(frame.size.width);
        double recoil = 0.0;
        for (int y = fixture.exitY + 4; y <= fixture.endY - 6; y += 4) {
            glReadPixels(0, y, frame.size.width, 1, GL_RGBA, GL_UNSIGNED_BYTE, row.data());
            double weighted = 0, coverage = 0;
            for (int x = 285; x < frame.size.width; ++x) {
                const auto value = *std::max_element(row[x].begin(), row[x].begin() + 3);
                weighted += x * value;
                coverage += value;
            }
            Require(coverage > 0.0, "The rendered terminal fan has a missing cross section");
            const pxVec2 point(weighted / coverage, y);
            recoil = std::max(recoil, -glm::dot(point - start, chord));
            centerline.push_back(point);
        }
        const auto turn = MaxScreenTurn(centerline);
        std::cout << fixture.name << ',' << recoil << ',' << turn << ',' << centerline.size() - 1 << '\n';
        if (strict) Require(recoil <= 1.0 && turn < 34.0, "A terminal fan still makes a hooked screen turn");
    }

    const auto appearance = RelationEdgeStyle({0, 1, "co-occurrence", RelationOrigin::Explicit, false, {}},
                                               EdgeLayer::Highlight);
    const BundleStrand strand{{frame.Point(178, 84, 38), frame.Point(580, 323, 30), appearance}, {0, 0, 0}};
    const BundleCorridor bridge{frame.Point(218, 172, 25), frame.Point(538, 172, 20), 52, 0, 1};
    bundles.Upload(std::span(&strand, 1), {bridge});
    frame.Clear();
    pass.Draw(frame.View(), {}, empty, empty, {}, nullptr, bundles.Draws());
    Require(Probe(frame.View(), bridge.exit) > 5 && Probe(frame.View(), bridge.entry) > 5,
            "The oblique bridge missed a pole");
    Save(frame, (prefix + "-bridge.ppm").c_str());
    std::vector<pxVec2> centerline;
    std::array<Pixel, 77> column{};
    for (int x = 220; x <= 536; x += 4) {
        constexpr int bottom = 134;
        glReadPixels(x, bottom, 1, static_cast<GLsizei>(column.size()), GL_RGBA, GL_UNSIGNED_BYTE, column.data());
        double weighted = 0, coverage = 0;
        for (std::size_t i = 0; i < column.size(); ++i) {
            const auto value = *std::max_element(column[i].begin(), column[i].begin() + 3);
            weighted += (bottom + i) * value;
            coverage += value;
        }
        Require(coverage > 0.0, "The oblique bridge has a missing cross section");
        centerline.emplace_back(x, weighted / coverage);
    }
    const auto turn = MaxScreenTurn(centerline);
    std::cout << "bridge,0," << turn << ',' << centerline.size() << '\n';
    if (strict) Require(turn < 21.0 && BundleDetailAt(bridge, frame.View()).stepsPerLeg == 12,
                        "The bridge bends sharply at its close sampling level");
}
}  // namespace

int main(int argc, char** argv) try {
    using namespace explorer;
    pixie::Window window;
    Require(window.Create(800, 450, "Explorer edge pass test", false), "Cannot create the test window");
    window.MakeCurrent();
    Require(pixie::LoadGl(), "Cannot load OpenGL");
    const auto size = window.GetFramebufferSize();
    Require(size.width >= 800 && size.height >= 450, "The edge test needs an 800 by 450 framebuffer");
    const Frame frame{size, glm::perspective(glm::radians(52.0), double(size.width) / size.height, 0.15, 1600.0)};
    EdgePass pass;
    if (argc == 4 && std::string_view(argv[1]) == "--fan-probe") {
        InspectTerminalFans(frame, pass, argv[2], std::string_view(argv[3]) == "candidate");
        Require(glGetError() == GL_NO_ERROR, "OpenGL reported a terminal fan error");
        return 0;
    }
    EdgeBuffer base, neighbors, selected;
    const std::array<const EdgeBuffer*, 1> baseDraws{&base};
    const auto draw = [&] {
        pass.Draw(frame.View(), base.Empty() ? std::span<const EdgeBuffer* const>{} : baseDraws, neighbors, selected);
    };
    const auto style = [](std::string_view type, EdgeLayer layer, std::optional<double> score = {},
                          RelationOrigin origin = RelationOrigin::Authored) {
        return RelationEdgeStyle({0, 1, type, origin, true, score}, layer);
    };
    const auto line = [&](int y, double depth, EdgeStyle appearance) {
        return EdgeSegment{frame.Point(42, y, depth), frame.Point(758, y, depth), appearance};
    };
    const auto compatible = style("compatible", EdgeLayer::Highlight);
    const auto incompatible = style("incompatible", EdgeLayer::Highlight);
    const auto weak = style("prefers", EdgeLayer::Highlight, 0.0);
    const auto strong = style("prefers", EdgeLayer::Highlight, 1.0);
    Require(style("requires-theme", EdgeLayer::Base, {}, RelationOrigin::Explicit).treatment.z == 1.0f &&
            style("requires-scoped-value", EdgeLayer::Base, {}, RelationOrigin::Derived).treatment.z == 1.0f &&
            style("removes-property", EdgeLayer::Base, {}, RelationOrigin::Explicit).treatment.z == 1.0f &&
            style("template-condition", EdgeLayer::Base, {}, RelationOrigin::Explicit).treatment.z == 0.0f,
            "Restriction classification differed");
    Require(style("requires", EdgeLayer::Base, 0.75).treatment.y == 0.0f &&
            style("requires", EdgeLayer::Base, 0.9).treatment.y > 0.0f, "Halo intensity threshold differed");
    const Edge stock{0, 1, "uses-property", {}, 0.95, {}};
    Require(!Imported(stock).intensity, "Imported layout weight became relation intensity");

    const std::array context{
        line(415, 30, StructuralEdgeStyle()),
        line(390, 30, style("uses-property", EdgeLayer::Base, {}, RelationOrigin::Explicit)),
        line(365, 30, style("co-occurrence", EdgeLayer::Base, {}, RelationOrigin::Derived)),
        line(355, 200, style("co-occurrence", EdgeLayer::Base, {}, RelationOrigin::Derived)),
        EdgeSegment{frame.Point(42, 95, 3.0), frame.Point(758, 95, 55.0), StructuralEdgeStyle()},
        EdgeSegment{frame.Point(42, 38, -1.0), frame.Point(758, 38, 42.0), StructuralEdgeStyle()},
        EdgeSegment{pxVec3f(-1, 0, 2), pxVec3f(1, 0, 2), strong}};
    base.Upload(context);
    const std::array incident{line(340, 30, style("compatible", EdgeLayer::Incident))};
    neighbors.Upload(incident);

    std::vector strokes{line(305, 12, compatible), line(273, 800, compatible), line(240, 38, incompatible),
                        line(210, 38, weak), line(180, 38, strong)};
    const auto start = frame.Point(275, 130, 44), target = frame.Point(620, 130, 44);
    strokes.push_back({start, target, compatible});
    AddEdgeArrow(strokes, pxVec3(start), pxVec3(target), 0.45, compatible);
    Require(strokes.size() == 8, "Directed highlight did not emit two arrow arms");
    selected.Upload(strokes);

    frame.Clear();
    draw();
    for (int dy = -8; dy <= 8; ++dy)
        Require(Strength(400, 305 + dy) == Strength(400, 273 + dy), "Screen width changed with projection depth");
    const auto nearWidth = Strength(400, 306);
    Require(nearWidth > 50 && Strength(400, 307) == 0, "Plain highlight exceeded its screen-space width");

    int gaps = 0, dashPeak = 0;
    for (int x = 200; x < 250; ++x) {
        const auto pixel = Read(x, 240);
        gaps += pixel[0] == 0;
        if (pixel[0]) Require(pixel[0] > pixel[1], "Restriction is missing its red tint");
        dashPeak = std::max(dashPeak, static_cast<int>(pixel[0]));
    }
    Require(gaps >= 10 && gaps <= 25 && dashPeak > 140, "Restriction did not show a repeated dash pattern");
    Require(Strength(400, 180) > Strength(400, 210) && Strength(400, 183) > 0 &&
            Strength(400, 185) == 0 && Strength(400, 212) == 0, "Explicit intensity did not control the SDR core and local halo");
    Require(Strength(400, 365) == 0 && Strength(400, 340) == 0,
            "Inspecting a row did not isolate the chosen stroke");
    Require(Strength(608, 133) > 30 && Strength(608, 127) > 30, "Selected direction arrow was absent");
    float clearDepth = 0;
    glReadPixels(400, 305, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &clearDepth);
    Require(clearDepth == 1.0f, "Translucent edges wrote depth");

    selected.Reset();
    frame.Clear();
    draw();
    const auto near = Strength(57, 95), middle = Strength(500, 95), far = Strength(738, 95);
    Require(near < middle && middle < far, "Near-camera fade was not local and gradual");
    const auto distant = Strength(400, 355), contextual = Strength(400, 365);
    Require(distant > 0 && distant * 4 < contextual, "Distant background strokes did not yield to context");
    Require(Strength(400, 225) == 0, "Behind-camera geometry leaked into the view");
    Require(Strength(790, 38) > 5 && Strength(700, 38) < Strength(790, 38),
            "A near-plane crossing lost its gradual fade or its visible segment");
    Require(Strength(400, 340) > 60, "A direct incident stroke was lost");

    const auto localStyle = style("uses-property", EdgeLayer::Base, {}, RelationOrigin::Explicit);
    const std::array local{line(200, 1.0, localStyle), line(215, 6.5, localStyle), line(230, 10.5, localStyle),
                           line(245, 30.0, localStyle)};
    base.Upload(local);
    frame.Clear();
    draw();
    Require(Strength(400, 200) == 0 && Strength(400, 215) > 15 && Strength(400, 216) >= 2 &&
            Strength(400, 230) > Strength(400, 215) && Strength(400, 246) == 0,
            "Nearby straight edges lost their readable core, pixel width or near-camera fade");

    const std::array structure{line(200, 12, IncidentStructuralEdgeStyle(7)),
                               line(215, 12, IncidentStructuralEdgeStyle(106))};
    neighbors.Upload(structure);
    frame.Clear();
    pass.Draw(frame.View(), {}, neighbors, selected);
    Require(Strength(400, 200) > Strength(400, 215) * 1.4 &&
            Strength(400, 201) > 30 && Strength(400, 202) == 0 &&
            Strength(400, 216) < Strength(400, 201),
            "The structural selection lost its near contrast or brightened a dense fan");

    VertexMarkers markers(1);
    const auto center = frame.Point(400, 180, 12);
    markers.Set(0, {pxVec3(center), {}, 0.8, 0}, {0.17f, 0.5f, 0.69f}, Node{});
    markers.Create();
    selected.Upload(strokes);
    frame.Clear();
    markers.Draw(frame.View(), NoItem);
    const auto sphere = Read(400, 180);
    Require(sphere[2] > 50, "The opaque test sphere was missing");
    draw();
    Require(Read(400, 180) == sphere, "An edge behind the sphere drew through its depth");
    if (argc >= 2) Save(frame, argv[1]);
    const std::array front{line(180, 8, strong)};
    selected.Upload(front);
    draw();
    Require(Read(400, 180) != sphere, "A foreground edge did not blend over the sphere");

    EdgeBundles bundles;
    EdgeBuffer empty;
    const BundleStrand strand{line(225, 140, compatible), {0, 0, 0}};
    BundleCorridor corridor{frame.Point(330, 270, 140), frame.Point(470, 270, 140), 40, 0, 600};
    const auto shifted = [&](double amount) {
        return pixie::View(glm::translate(pxMat4(1.0), pxVec3(0, 0, amount)), frame.projection, size);
    };
    const auto farView = frame.View(), middleView = shifted(70), closeView = shifted(108);
    const auto farBundle = BundleDetailAt(corridor, farView);
    const auto midBundle = BundleDetailAt(corridor, middleView);
    const auto closeBundle = BundleDetailAt(corridor, closeView);
    Require(farBundle.distantFraction == 1 && farBundle.submitted == 30 &&
            midBundle.distantFraction > 0 && midBundle.distantFraction < 1 &&
            midBundle.submitted > farBundle.submitted && midBundle.submitted < closeBundle.submitted &&
            closeBundle.distantFraction == 0 && closeBundle.submitted == corridor.count &&
            farBundle.stepsPerLeg == 6 && midBundle.stepsPerLeg == 12 && closeBundle.stepsPerLeg == 12,
            "Bundle distance did not progressively reveal the routed strands");
    auto incidentCorridor = corridor;
    incidentCorridor.count = 800;
    const auto incidentFar = BundleDetailAt(incidentCorridor, farView, EdgeLayer::Incident);
    Require(incidentFar.submitted == incidentCorridor.count && incidentFar.strandLimit > incidentCorridor.count &&
            incidentFar.colorScale < 1.0f && incidentFar.opacityScale < 1.0f,
            "Incident corridors applied a distant strand budget or lost density attenuation");
    std::vector<BundleStrand> dense(corridor.count, strand);
    bundles.Upload(dense, {corridor});
    const auto drawBundle = [&](const pixie::View& view, EdgeLayer layer = EdgeLayer::Base) {
        frame.Clear();
        if (layer == EdgeLayer::Base) pass.Draw(view, {}, empty, empty, {}, nullptr, bundles.Draws());
        else pass.Draw(view, {}, empty, empty, {}, nullptr, {}, bundles.Draws());
    };
    const auto verifyPoles = [&](const pixie::View& view, const BundleCorridor& pins, const BundleStrand& witness,
                                 EdgeLayer layer = EdgeLayer::Base) {
        drawBundle(view, layer);
        const auto bridge = (pins.exit + pins.entry) * 0.5f;
        const auto direct = (witness.edge.from + witness.edge.to) * 0.5f;
        const auto peak = Probe(view, bridge);
        Require(Probe(view, pins.exit) > 5 && Probe(view, pins.entry) > 5 && peak > 5 && Probe(view, direct) == 0,
                "The rendered bundle missed a pole or left a direct shortcut");
        return peak;
    };
    const auto farBundleCenter = verifyPoles(farView, corridor, strand);
    Require(farBundleCenter > 35 && Strength(330, 270) > 25 && Strength(470, 270) > 25 &&
            Strength(400, 225) == 0, "A far bundle did not pass through its poles and shared corridor");
    if (argc >= 3) Save(frame, argv[2]);
    verifyPoles(middleView, corridor, strand);
    const auto closeBundleCenter = verifyPoles(closeView, corridor, strand);
    Require(closeBundleCenter < 138, "A close dense corridor exceeded its color limit");
    corridor.count = farBundle.submitted;
    bundles.Upload(std::span(dense).first(corridor.count), {corridor});
    drawBundle(farView);
    Require(Probe(farView, (corridor.exit + corridor.entry) * 0.5f) == farBundleCenter,
            "Extra far strands accumulated light beyond the density budget");

    corridor.count = 1;
    const BundleStrand restricted{line(225, 140, incompatible), {0, 0, 0}};
    bundles.Upload(std::span(&restricted, 1), {corridor});
    drawBundle(farView);
    int bundleDashGaps = 0;
    for (int x = 350; x < 450; ++x) bundleDashGaps += Strength(x, 270) == 0;
    Require(bundleDashGaps >= 20 && bundleDashGaps <= 55, "Dashed marking was lost along a bundled corridor");

    const BundleStrand compact{{frame.Point(366, 216, 140), frame.Point(434, 216, 140), compatible},
                               {0, 0, 0}};
    const BundleCorridor compactPins{frame.Point(387, 232, 140), frame.Point(413, 232, 140), 40, 0, 1};
    bundles.Upload(std::span(&compact, 1), {compactPins});
    const auto extremeView = shifted(125);
    const auto wide = pixie::View(extremeView.ViewMatrix(),
        glm::perspective(glm::radians(67.0), double(size.width) / size.height, 0.15, 1600.0), size);
    verifyPoles(extremeView, compactPins, compact);
    verifyPoles(wide, compactPins, compact);
    verifyPoles(wide, compactPins, compact, EdgeLayer::Incident);
    if (argc >= 4) Save(frame, argv[3]);

    const auto bridgeArrows = [&](bool directed, bool reverse) {
        constexpr int y = 224;
        BundleStrand path{{frame.Point(100, y, 30), frame.Point(700, y, 30), compatible}, {0, 0, 0}};
        BundleCorridor poles{frame.Point(220, y, 30), frame.Point(580, y, 30), 0, 0, 1};
        if (reverse) {
            std::swap(path.edge.from, path.edge.to);
            std::swap(poles.exit, poles.entry);
        }
        bundles.Upload(std::span(&path, 1), {poles});
        frame.Clear();
        pass.Draw(frame.View(), {}, empty, empty, {}, nullptr, {}, {}, bundles.Draws(), directed);
        std::array<int, 2> coverage{};
        double weighted = 0;
        for (int x = 221; x < 580; ++x) {
            const auto strength = Strength(x, y + 3);
            coverage[x >= 400] += strength;
            weighted += x * strength;
        }
        if (!directed) {
            Require(coverage[0] + coverage[1] == 0, "An undirected corridor rendered arrow arms");
            return 0.0;
        }
        Require(coverage[0] > 30 && coverage[1] > 30, "A directed corridor lost one of its two arrows");
        return weighted / (coverage[0] + coverage[1]);
    };
    bridgeArrows(false, false);
    const auto forwardArrowArms = bridgeArrows(true, false);
    const auto reverseArrowArms = bridgeArrows(true, true);
    Require(reverseArrowArms - forwardArrowArms > 5.0, "Reversing a relation did not reverse its arrowheads");

    std::vector<EdgeSegment> loop;
    const auto loopCenter = pxVec3(frame.Point(400, 210, 30));
    const auto loopApproach = AddEdgeLoop(loop, loopCenter, 0.55, compatible);
    AddEdgeArrow(loop, loopApproach, loopCenter, 0.55, compatible);
    Require(loop.size() == 18 && loop.front().from == loop[15].to, "The directed self-loop did not close with an arrow");
    selected.Upload(loop);
    frame.Clear();
    pass.Draw(frame.View(), {}, empty, selected);
    int loopTop = 0;
    for (int y = 238; y < 249; ++y) loopTop = std::max(loopTop, Strength(400, y));
    Require(loopTop > 40 && Strength(400, 225) == 0, "A directed self-loop did not retain its open interior");
    Require(glGetError() == GL_NO_ERROR, "OpenGL reported an edge-pass error");
    std::cout << glGetString(GL_RENDERER) << '\n'
              << "Width matched at depths 12 and 800. Restriction gaps: " << gaps
              << ". Fade RGB peak: " << near << ", " << middle << ", " << far
              << ". Background RGB peak, context to distance: " << contextual << ", " << distant << ".\n"
              << "Bundle strands far/middle/near: " << farBundle.submitted << "/" << midBundle.submitted
              << "/" << closeBundle.submitted << ". Curved dash gaps: " << bundleDashGaps
              << ". Dense near RGB peak: " << closeBundleCenter << ".\n"
              << "Rasterized both poles with no shortcut at far, middle, near and extreme distances, "
                 "with a wider lens and in the incident pass.\n"
              << "Small selected hierarchies used wider and brighter strokes than dense fans.\n"
              << "Selected corridors rendered two reversible arrows for directed links and none for undirected links.\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
