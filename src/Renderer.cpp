#include "Renderer.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <glm/ext/matrix_clip_space.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace explorer {
namespace {
constexpr int PanelTop = 221;
constexpr int RowHeight = 21;
const pxColorRgba Ink{225, 235, 243};
const pxColorRgba Muted{146, 164, 186};
const pxColorRgba Accent{121, 221, 217};
const pxColorRgba Highlight{252, 214, 128};
const std::array<pxColorRgba, 3> DomainLabel{{{95, 221, 212}, {240, 168, 109}, {176, 154, 247}}};
const std::array<pxVec3f, 3> DomainMesh{{{0.16f, 0.73f, 0.67f},
                                        {0.86f, 0.44f, 0.22f},
                                        {0.46f, 0.29f, 0.82f}}};
constexpr int RootMesh = 3, StructuralMesh = 4, RelationMesh = 5, FirstVolumeMesh = 6;

int Domain(std::string_view source) {
    if (source == "catalog") return 0;
    if (source == "outfits") return 1;
    if (source == "prefabs") return 2;
    return RootMesh;
}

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

std::string Title(const Node& node) {
    if (node.source == "catalog" && node.kind == "domain") return "Catalog";
    if (node.source == "outfits" && node.kind == "domain") return "Outfits";
    if (node.source == "prefabs" && node.kind == "domain") return "Prefabs";
    return node.label;
}

std::string Weight(double weight) {
    std::array<char, 48> text{};
    const auto converted = std::to_chars(text.data(), text.data() + text.size(), weight);
    return {text.data(), converted.ptr};
}

std::size_t Utf8Length(unsigned char lead) {
    if (lead < 0x80) return 1;
    if (lead < 0xe0) return 2;
    if (lead < 0xf0) return 3;
    return 4;
}

std::vector<std::string_view> Wrap(pixie::Font& font, std::string_view text, int width) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = start, breakpoint = start;
        while (end < text.size() && text[end] != '\n') {
            const auto next = std::min(text.size(), end + Utf8Length(static_cast<unsigned char>(text[end])));
            if (end > start && font.Measure(text.substr(start, next - start), 14).x > width) break;
            if (text[end] == ' ') breakpoint = end + 1;
            end = next;
        }
        if (end < text.size() && text[end] != '\n' && breakpoint > start) end = breakpoint;
        if (end == start && text[start] == '\n') {
            lines.emplace_back();
        } else {
            lines.push_back(text.substr(start, end - start));
        }
        start = end < text.size() && text[end] == '\n' ? end + 1 : end;
    }
    return lines;
}
}

int PanelWidth(int framebufferWidth) {
    return std::clamp(framebufferWidth / 3, 282, 398);
}

Renderer::Renderer(const Graph& graph, const std::vector<Placement>& layout)
    : graph_(graph), layout_(layout),
      summary_(std::to_string(graph.nodes.size()) + " vertices  /  " +
               std::to_string(graph.edges.size()) + " edges  /  " +
               std::to_string(graph.dimensions.size()) + " dimensions") {
    std::string error;
    const auto* windowsRoot = std::getenv("WINDIR");
    if (!windowsRoot) throw std::runtime_error("Cannot locate the Windows font directory");
    font_ = pixie::Font::Load(std::filesystem::path(windowsRoot) / "Fonts/segoeui.ttf", error);
    if (!font_) throw std::runtime_error("Cannot load Segoe UI: " + error);
    if (!meshRenderer_.Create(256) || !shapes_.Create() || !sprites_.Create()) {
        throw std::runtime_error("Cannot create the Pixie rendering passes");
    }
    std::array<pixie::Mesh3D, 10> batch;
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        const auto domain = Domain(graph.At(vertex).source);
        const auto& place = layout[vertex];
        Marker(batch[domain], place.position, place.radius);
        if (graph.At(vertex).depth <= 2 && domain < RootMesh && !graph.At(vertex).children.empty()) {
            Outline(batch[FirstVolumeMesh + domain], place.volume, graph.At(vertex).depth == 1 ? 0.10 : 0.035);
        }
    }
    for (const auto& edge : graph.edges) {
        const auto structural = edge.type == "contains";
        Beam(batch[structural ? StructuralMesh : RelationMesh], layout[edge.from].position,
             layout[edge.to].position, structural ? 0.043 : 0.026);
    }
    const std::array<pxVec3f, 10> colors{{DomainMesh[0], DomainMesh[1], DomainMesh[2],
        {0.65f, 0.76f, 0.87f}, {0.048f, 0.090f, 0.15f}, {0.13f, 0.085f, 0.19f},
        DomainMesh[0] * 0.39f, DomainMesh[1] * 0.39f, DomainMesh[2] * 0.39f, {0.0f, 0.0f, 0.0f}}};
    for (std::size_t i = 0; i < batch.size(); ++i) {
        if (batch[i].triangles.empty()) continue;
        if (!meshes_[i].Create(batch[i])) throw std::runtime_error("Cannot upload a graph batch");
        draws_.push_back(DrawMesh(meshes_[i], colors[i]));
    }
}

Renderer::~Renderer() {
    selectionVolume_.Destroy();
    for (auto& mesh : meshes_) mesh.Destroy();
    text_.Destroy();
    sprites_.Destroy();
    shapes_.Destroy();
    meshRenderer_.Destroy();
}

void Renderer::Rect(double x, double y, double width, double height, pxColorRgba color) {
    pixie::ShapeInstance shape;
    shape.position = {static_cast<float>(x + width / 2), static_cast<float>(y + height / 2)};
    shape.scale = {static_cast<float>(width / 2), static_cast<float>(height / 2)};
    shape.color = color;
    shapes_.Submit(pixie::ShapeKind::Quad, shape);
}

void Renderer::Label(std::string_view string, double x, double y, int size, pxColorRgba color) {
    text_.SubmitPixels(sprites_, *font_, string, {x, y}, size, color);
}

void Renderer::LayoutInspector(std::optional<Vertex> selected, int width) {
    rows_.clear();
    if (!selected) return;
    const auto& node = graph_.At(*selected);
    const auto add = [&](std::string_view value, pxColorRgba color, std::optional<Vertex> target = {}) {
        for (const auto line : Wrap(*font_, value, std::max(60, width - 48))) {
            rows_.push_back({std::string(line), color, target});
        }
    };
    add(Title(node), Ink);
    add(node.kind + "  /  " + node.type + "  /  depth " + std::to_string(node.depth), Accent);
    add("Vertex ID", Muted);
    add(node.id, Ink);
    if (!node.sourceId.empty()) add("Source ID  " + node.sourceId, Ink);
    if (!node.source.empty()) add("Source  " + node.source + ".json" + node.pointer, Ink);
    if (!node.group.empty()) add("Group  " + node.group, Ink);
    if (node.type != "object" && node.type != "array" && node.type != "root") {
        add("Value", Muted);
        add(node.value.empty() ? "\"\"" : node.value, Ink);
    }
    for (const auto& axis : graph_.dimensions) {
        if (axis.axis != *selected) continue;
        add("Dimension  " + axis.name, Accent);
        add(std::to_string(axis.cardinality) + " unique IDs  /  " +
            std::to_string(axis.declarations) + " declarations", Ink);
        if (axis.multiple) add("Multiple selections", Muted);
        if (axis.customEntries) add("Custom entries supported", Muted);
    }
    if (node.parent) add("Parent  " + Title(graph_.At(*node.parent)), Highlight, node.parent);
    if (!node.children.empty()) add("Children  " + std::to_string(node.children.size()), Muted);
    for (const auto child : node.children) add(">  " + Title(graph_.At(child)), Accent, child);
    if (!node.relations.empty()) add("Declared connections  " + std::to_string(node.relations.size()), Muted);
    for (const auto relation : node.relations) {
        const auto& edge = graph_.edges[relation];
        const auto other = edge.from == *selected ? edge.to : edge.from;
        add((edge.from == *selected ? "> " : "< ") + edge.type +
            " [" + Weight(edge.weight) + "]  " + Title(graph_.At(other)), Accent, other);
        if (!edge.qualifier.empty()) add(edge.qualifier, Muted);
    }
}

std::optional<Vertex> Renderer::InspectorTarget(double y, int scroll) const {
    if (y < PanelTop) return std::nullopt;
    const auto index = static_cast<std::size_t>((y - PanelTop) / RowHeight) + scroll;
    return index < rows_.size() ? rows_[index].target : std::nullopt;
}

int Renderer::ScrollLimit(int height) const {
    return std::max(0, static_cast<int>(rows_.size()) - std::max(1, (height - PanelTop - 16) / RowHeight));
}

void Renderer::DrawInspector(const Selection& selection, pixie::FramebufferSize size) {
    const auto panel = PanelWidth(size.width);
    const auto left = size.width - panel;
    Rect(left, 0, panel, size.height, {15, 23, 35});
    Rect(left, 0, 1, size.height, {55, 74, 96});
    Rect(left + 24, 31, 32, 3, Accent);
    Label("Cat Girl Graph Explorer", left + 24, 47, 25, Ink);
    Label(summary_, left + 24, 85, 14, Muted);
    for (int i = 0; i < 3; ++i) {
        const auto x = left + 25 + i * (panel - 44) / 3;
        Rect(x, 119, 7, 7, DomainLabel[i]);
        Label(std::array{"Catalog", "Outfits", "Prefabs"}[i], x + 12, 114, 14, Ink);
    }
    Rect(left + 24, 149, panel - 48, 1, {49, 65, 84});
    Label("Vertex inspector", left + 24, 169, 21, Ink);
    if (!selection.Current()) {
        Label("Select a vertex in the viewport.", left + 24, PanelTop, 15, Muted);
        Label("1  Catalog   2  Outfits   3  Prefabs", left + 24, PanelTop + 31, 14, Accent);
        return;
    }
    const auto scroll = std::min(selection.Scroll(), ScrollLimit(size.height));
    for (int row = scroll, y = PanelTop; row < static_cast<int>(rows_.size()) && y + RowHeight < size.height;
         ++row, y += RowHeight) {
        if (rows_[row].target) Rect(left + 18, y - 2, panel - 36, RowHeight - 1, {20, 34, 49});
        Label(rows_[row].text, left + 24, y, 14, rows_[row].color);
    }
}

void Renderer::Draw(const Navigation& navigation, const Selection& selection, pixie::FramebufferSize size) {
    const auto viewport = navigation.Camera().Viewport();
    const auto panel = PanelWidth(size.width);
    if (selection.Current() != previousSelection_ || panel != previousPanelWidth_) {
        LayoutInspector(selection.Current(), panel);
        selectionVolume_.Destroy();
        if (selection.Current() && !graph_.At(*selection.Current()).children.empty()) {
            pixie::Mesh3D box;
            Outline(box, layout_[*selection.Current()].volume, 0.047);
            if (!selectionVolume_.Create(box)) throw std::runtime_error("Cannot upload selected volume");
        }
        previousSelection_ = selection.Current();
        previousPanelWidth_ = panel;
    }
    glViewport(0, 0, viewport.width, viewport.height);
    glClearColor(0.029f, 0.045f, 0.070f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    const auto view = navigation.Camera().MakeView();
    if (!meshRenderer_.Draw(view, draws_)) throw std::runtime_error("Pixie rejected the graph mesh pass");
    if (selectionVolume_.IsValid()) {
        const auto outline = DrawMesh(selectionVolume_, {0.86f, 0.58f, 0.22f});
        if (!meshRenderer_.Draw(view, std::span(&outline, 1))) throw std::runtime_error("Pixie rejected the selection pass");
    }
    glViewport(0, 0, size.width, size.height);
    glDisable(GL_DEPTH_TEST);
    const pixie::View screen(pxMat4(1.0),
        glm::ortho(0.0, static_cast<double>(size.width), static_cast<double>(size.height), 0.0, -1.0, 1.0), size);

    for (const auto root : graph_.At(graph_.root).children) {
        const auto& volume = layout_[root].volume;
        auto anchor = volume.Center();
        anchor.y = volume.high.y;
        const auto projection = navigation.Camera().WorldToScreen(anchor);
        if (projection && projection->pixel.x > 10 && projection->pixel.x < viewport.width - 85 &&
            projection->pixel.y > 38 && projection->pixel.y < size.height - 80) {
            const auto title = Title(graph_.At(root));
            const auto px = projection->pixel.x + 9, py = projection->pixel.y - 22;
            Rect(px - 5, py - 2, font_->Measure(title, 17).x + 10, 23, {12, 21, 33, 238});
            Label(title, px, py, 17, DomainLabel[Domain(graph_.At(root).source)]);
        }
    }
    if (selection.Current()) {
        const auto projection = navigation.Camera().WorldToScreen(layout_[*selection.Current()].position);
        if (projection && projection->pixel.x > 0 && projection->pixel.x < viewport.width &&
            projection->pixel.y > 0 && projection->pixel.y < size.height) {
            pixie::ShapeInstance ring;
            ring.position = {static_cast<float>(projection->pixel.x), static_cast<float>(projection->pixel.y)};
            ring.scale = {10.0f, 10.0f};
            ring.color = Highlight;
            shapes_.Submit(pixie::ShapeKind::Ring, ring);
        }
    }
    Rect(0, size.height - 54, viewport.width, 54, {12, 20, 31, 245});
    Label("Left click  Select   /   Right drag  Rotate   /   Middle drag  Pan   /   Wheel or W/S  Zoom", 18, size.height - 46, 14, Ink);
    Label("A/D/Q/E  Move   /   Shift+W/S  Fly   /   F  Focus   /   Home  Reset   /   Arrows  Traverse", 18, size.height - 24, 14, Muted);
    DrawInspector(selection, size);
    shapes_.Flush(screen);
    sprites_.Flush(screen);
}

void CaptureFrame(const std::filesystem::path& file, pixie::FramebufferSize size) {
    const auto stride = static_cast<std::size_t>(size.width) * 3;
    std::vector<char> pixels(stride * size.height);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, size.width, size.height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    std::ofstream output(file, std::ios::binary);
    output << "P6\n" << size.width << ' ' << size.height << "\n255\n";
    for (int y = size.height - 1; y >= 0; --y) output.write(pixels.data() + y * stride, stride);
    if (!output) throw std::runtime_error("Cannot write frame capture");
}
}  // namespace explorer
