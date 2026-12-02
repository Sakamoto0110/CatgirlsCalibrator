#include "Renderer.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <glm/ext/matrix_clip_space.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <ranges>
#include <stdexcept>

namespace explorer {
namespace {
const pxColorRgba Ink{231, 238, 248};
const pxColorRgba Muted{160, 176, 198};
const pxColorRgba Accent{120, 224, 221};
const pxColorRgba Highlight{255, 211, 118};
const pxColorRgba Authored{250, 135, 205};
const pxColorRgba Alert{252, 159, 134};
const std::array<pxColorRgba, 8> RegionColors{{
    {119, 217, 211}, {188, 163, 252}, {135, 199, 255}, {137, 223, 179},
    {252, 190, 121}, {250, 155, 166}, {248, 170, 228}, {180, 205, 148}
}};

pxVec3f ToMeshColor(pxColorRgba color) {
    return {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f};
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
    if (node.kind == "domain") return node.source + ".json";
    if (node.kind == "property" && node.label.size() > 36) return node.pointer;
    return node.label;
}

std::string FieldContext(const Graph& graph, Vertex vertex) {
    const auto& field = graph.At(vertex);
    auto context = Title(field);
    if (field.kind != "property" || !field.parent) return context;
    bool foundRecord = false;
    for (auto parent = field.parent; parent; parent = graph.At(*parent).parent) {
        const auto& owner = graph.At(*parent);
        if (!foundRecord && owner.depth > 1 && !owner.sourceId.empty()) {
            const auto name = field.source == "prefabs" ? owner.sourceId : Title(owner);
            context = name + " / " + context;
            foundRecord = true;
        } else if (owner.kind == "parameter") {
            context = Title(owner) + " / " + context;
            break;
        }
    }
    return context;
}

std::string PathLabel(const std::filesystem::path& path) {
    const auto bytes = path.u8string();
    return {bytes.begin(), bytes.end()};
}

std::string SourceLocation(const Node& node) {
    return node.source.empty() ? "Synthetic dataset root" : node.source + ".json#" + node.pointer;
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

int PanelWidth(int width) {
    return std::clamp(width * 31 / 100, 329, 475);
}

pxColorRgba RelationColor(std::string_view type) {
    if (type == "manual-link") return Authored;
    if (type == "template-condition") return {252, 186, 93};
    if (type == "default" || type == "prefab-default" || type == "fixed") return {111, 223, 179};
    if (type == "requires-theme" || type == "allows-value") return {212, 157, 239};
    if (type == "template-input" || type == "piece-template-property") return {119, 189, 245};
    if (type == "uses-list") return {123, 226, 224};
    if (type == "removes-property") return {252, 145, 159};
    return {179, 197, 222};
}

Renderer::Renderer(const Graph& graph, const SemanticMap& map) : graph_(graph), map_(map) {
    std::string error;
    const auto* windowsRoot = std::getenv("WINDIR");
    if (!windowsRoot) throw std::runtime_error("Cannot locate the Windows font directory");
    font_ = pixie::Font::Load(std::filesystem::path(windowsRoot) / "Fonts/segoeui.ttf", error);
    if (!font_) throw std::runtime_error("Cannot load Segoe UI: " + error);
    if (!meshRenderer_.Create(256) || !shapes_.Create() || !sprites_.Create()) {
        throw std::runtime_error("Cannot create the Pixie rendering passes");
    }

    for (std::size_t index = 0; index < map_.Macros().size(); ++index) {
        const auto& region = map_.Macros()[index];
        const auto baseColor = ToMeshColor(RegionColors[index]);
        const auto box = region.placement.volume;
        const auto lower = box.low, upper = box.high;
        pixie::Mesh3D panel;
        Face(panel, lower, {upper.x, lower.y, lower.z}, {upper.x, upper.y, lower.z});
        Face(panel, lower, {upper.x, upper.y, lower.z}, {lower.x, upper.y, lower.z});
        auto& surface = regionMeshes_[index * 2];
        if (!surface.Create(panel)) throw std::runtime_error("Cannot upload a macro region surface");
        draws_.push_back(DrawMesh(surface, baseColor * 0.093f + pxVec3f(0.012f, 0.021f, 0.032f)));

        pixie::Mesh3D markers;
        Outline(markers, box, 0.045);
        for (const auto& group : region.groups) {
            for (std::size_t i = 0; i < group.anchors.size(); ++i) {
                const auto& place = map_.Place(group.anchors[i]);
                Marker(markers, place.position, place.radius);
                if (i != 0) Beam(markers, map_.Place(group.anchors[i - 1]).position, place.position, 0.041);
            }
        }
        auto& topology = regionMeshes_[index * 2 + 1];
        if (!topology.Create(markers)) throw std::runtime_error("Cannot upload a macro region batch");
        draws_.push_back(DrawMesh(topology, baseColor * 0.67f));
    }
}

Renderer::~Renderer() {
    relationMesh_.Destroy();
    for (auto& mesh : regionMeshes_) mesh.Destroy();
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

void Renderer::Label(std::string_view text, double x, double y, int size, pxColorRgba color) {
    text_.SubmitPixels(sprites_, *font_, text, {x, y}, size, color);
}

void Renderer::Ring(pxPoint point, float radius, pxColorRgba color) {
    pixie::ShapeInstance ring;
    ring.position = {static_cast<float>(point.x), static_cast<float>(point.y)};
    ring.scale = {radius, radius};
    ring.color = color;
    shapes_.Submit(pixie::ShapeKind::Ring, ring);
}

void Renderer::Button(std::string_view label, double x, double y, double width, Action action, bool enabled) {
    Rect(x, y, width, 29, enabled ? pxColorRgba{31, 47, 65} : pxColorRgba{20, 29, 42});
    Label(label, x + 10, y + 4, 14, enabled ? Ink : Muted);
    if (enabled) hits_.push_back({x, y, width, 29, action});
}

void Renderer::BuildPanel(const BrowseView& view, int width, const ManualEditor* manual) {
    rows_.clear();
    const auto add = [&](std::string_view value, pxColorRgba color, std::optional<Action> action = {}, bool heading = false) {
        for (const auto line : Wrap(*font_, value, std::max(65, width - 54))) {
            rows_.push_back({std::string(line), color, action, heading});
        }
    };
    const auto section = [&](std::string_view text) { add(text, Muted, {}, true); };
    const auto vertex = [&](std::string text, Vertex target, pxColorRgba color = Accent) {
        add(text, color, Action{ActionKind::Select, target});
    };
    const auto filter = manual ? manual->Filter() : LinkFilter::Both;
    const bool showImported = filter != LinkFilter::Authored;
    const bool showAuthored = manual && filter != LinkFilter::Imported;

    if (manual) {
        const auto& overlay = manual->Overlay();
        const auto command = [&](std::string label, ActionKind action, pxColorRgba color = Authored) {
            add(label, color, Action{action});
        };
        const auto rowsFor = [&](std::optional<Vertex> endpoint) {
            for (std::size_t i = 0; i < overlay.Links().size(); ++i) {
                const auto& link = overlay.Links()[i];
                const auto pair = overlay.Resolve(link.fields);
                if (endpoint && pair.from != endpoint && pair.to != endpoint) continue;
                const auto from = pair.from ? FieldContext(graph_, *pair.from) : std::string("unresolved origin");
                const auto to = pair.to ? FieldContext(graph_, *pair.to) : std::string("unresolved destination");
                const auto arrow = link.fields.direction == LinkDirection::Directed ? " > " : " - ";
                add(link.fields.title + "  /  " + from + arrow + to, Authored, Action{ActionKind::ManualInspect, i});
            }
        };
        if (!overlay.Error().empty()) {
            add(overlay.Error(), Alert);
            if (!overlay.Writable()) add(PathLabel(overlay.Path()), Muted);
        }
        if (overlay.Pending()) {
            section("UNSAVED CHANGES");
            if (!overlay.RecoveryPath().empty()) add("Recovery copy: " + PathLabel(overlay.RecoveryPath()), Ink);
            command("Retry save", ActionKind::ManualRetry);
            command("Discard pending changes", ActionKind::ManualDiscard, Muted);
        }
        if (overlay.DifferentRevision()) {
            add("Dataset revision changed. Endpoints are checked by canonical ID.", Alert);
        }
        if (!manual->Feedback().empty()) add(manual->Feedback(), overlay.Pending() ? Alert : Ink);
        if (const auto* draft = manual->Draft()) {
            section(manual->Editing() ? "EDIT AUTHORED LINK" : "NEW AUTHORED LINK");
            command("Title or description: " + (draft->title.empty() ? "(type here)" : draft->title),
                    ActionKind::ManualTitle, manual->Field() == TextField::Title ? Highlight : Authored);
            command("Annotation: " + (draft->note.empty() ? "(optional)" : draft->note),
                    ActionKind::ManualNote, manual->Field() == TextField::Note ? Highlight : Authored);
            const auto endpoints = overlay.Resolve(*draft);
            add("From: " + (endpoints.from ? FieldContext(graph_, *endpoints.from) :
                           draft->from.empty() ? "(choose a vertex)" : draft->from), Ink);
            if (view.node != NoItem) command("Use selected vertex as origin", ActionKind::ManualUseFrom);
            add("To: " + (endpoints.to ? FieldContext(graph_, *endpoints.to) :
                         draft->to.empty() ? "(choose a vertex)" : draft->to), Ink);
            if (view.node != NoItem) command("Use selected vertex as destination", ActionKind::ManualUseTo);
            command(draft->direction == LinkDirection::Directed ? "Directed  [selected]" : "Directed", ActionKind::ManualDirected);
            command(draft->direction == LinkDirection::Undirected ? "Undirected  [selected]" : "Undirected", ActionKind::ManualUndirected);
            command("Save link", ActionKind::ManualSave, Highlight);
            command("Cancel edit", ActionKind::ManualCancel, Muted);
        } else if (const auto* link = manual->Inspected()) {
            section("AUTHORED / MANUAL-LINK");
            add(link->fields.title, Authored, {}, true);
            add("Direction: " + std::string(DirectionName(link->fields.direction)), Ink);
            const auto endpoints = overlay.Resolve(link->fields);
            const auto endpoint = [&](const std::string& id, std::optional<Vertex> index, bool from) {
                const auto name = from ? std::string("From") : std::string("To");
                if (index) {
                    command(name + " / " + FieldContext(graph_, *index), from ? ActionKind::ManualFrom : ActionKind::ManualTo);
                    add(SourceLocation(graph_.At(*index)), Muted);
                } else {
                    add(name + " / unresolved in this dataset", Alert);
                }
                add(id, Ink);
            };
            endpoint(link->fields.from, endpoints.from, true);
            endpoint(link->fields.to, endpoints.to, false);
            if (!link->fields.note.empty()) add("Annotation: " + link->fields.note, Ink);
            add("Stable ID", Muted);
            add(link->id, Ink);
            if (overlay.Writable()) {
                if (manual->ConfirmDelete()) {
                    command("Confirm removal of this link", ActionKind::ManualConfirmDelete, Alert);
                    command("Keep link", ActionKind::ManualCancelDelete, Muted);
                } else {
                    command("Edit link", ActionKind::ManualEdit);
                    command("Remove link", ActionKind::ManualDelete, Alert);
                }
            }
            add("Created  " + link->createdAt, Muted);
            add("Updated  " + link->updatedAt, Muted);
            add("Authored against SHA-256  " + link->datasetSha256, Muted);
            return;
        } else if (manual->Library()) {
            section("AUTHORED LINKS  /  " + std::to_string(overlay.Links().size()));
            if (overlay.UnresolvedCount()) add(std::to_string(overlay.UnresolvedCount()) + " links have unresolved endpoints", Alert);
            if (overlay.Links().empty() && overlay.Writable()) add("No authored links", Muted);
            rowsFor(std::nullopt);
            section("OVERLAY FILE");
            add(PathLabel(overlay.Path()), Muted);
            return;
        } else if (view.node != NoItem && overlay.Writable()) {
            command("New link from selected vertex", ActionKind::ManualNew);
        }
        if (showAuthored && view.node != NoItem) {
            const auto authored = std::ranges::count_if(overlay.Links(), [&](const ManualLink& link) {
                const auto endpoints = overlay.Resolve(link.fields);
                return endpoints.from == view.node || endpoints.to == view.node;
            });
            if (authored) {
                section("AUTHORED RELATIONS  /  " + std::to_string(authored));
                rowsFor(view.node);
            }
        }
    }

    const SemanticMacro* macro = view.macro == NoItem ? nullptr : &map_.Macros().at(view.macro);
    if (view.node == NoItem) {
        if (!macro) {
            section("MACRODOMAINS");
            for (std::size_t i = 0; i < map_.Macros().size(); ++i) {
                const auto& region = map_.Macros()[i];
                add(region.label, RegionColors[i], Action{ActionKind::Macro, i});
            }
            section("SOURCE STRUCTURE");
            add("Browse the original JSON hierarchy", Accent, Action{ActionKind::Raw});
            section("RELATION TYPES");
            for (auto type : {"template-condition", "default", "requires-theme", "template-input", "uses-list", "removes-property"}) {
                add(type, RelationColor(type));
            }
            return;
        }
        section("SUBDOMAINS");
        for (std::size_t i = 0; i < macro->groups.size(); ++i) {
            const auto& group = macro->groups[i];
            add(group.label + "  /  " + std::to_string(group.anchors.size()), i == view.group ? Highlight : Accent,
                Action{ActionKind::Group, i});
            if (i != view.group) continue;
            for (const auto anchor : group.anchors) {
                vertex("    " + map_.Anchor(anchor)->label + "  /  " + graph_.At(anchor).label, anchor);
            }
        }
        return;
    }

    const auto& selected = graph_.At(view.node);
    const auto* anchor = map_.Anchor(view.node);
    const auto relationRow = [&](std::size_t index) {
        const auto& edge = graph_.edges[index];
        const bool incoming = edge.to == view.node && edge.from != view.node;
        const auto other = incoming ? edge.from : edge.to;
        add(edge.type + (incoming ? "  <  " : "  >  ") + FieldContext(graph_, incoming ? edge.from : other), RelationColor(edge.type),
            Action{ActionKind::Relation, index});
    };

    section("GRAPH ID");
    add(selected.id, Ink);
    if (!selected.source.empty()) {
        section("JSON ORIGIN");
        add(SourceLocation(selected), Ink);
    }
    if (showImported && view.relation != NoItem) {
        const auto& edge = graph_.edges.at(view.relation);
        const auto& from = graph_.At(edge.from);
        const auto& to = graph_.At(edge.to);
        section("IMPORTED RELATION");
        add(edge.type, RelationColor(edge.type), {}, true);
        vertex("From  /  " + FieldContext(graph_, edge.from), edge.from);
        add(from.id, Ink);
        vertex("To  /  " + Title(to), edge.to, RelationColor(edge.type));
        add(to.id, Ink);
        add(SourceLocation(to), Muted);
        add("Qualifier  " + (edge.qualifier.empty() ? std::string("(empty)") : edge.qualifier), Highlight);
        add("Weight  " + Weight(edge.weight) + "  /  uniform", Muted);
        section("PROVENANCE");
        add(SourceLocation(from), Ink);
        if (edge.type == "template-condition") add("Lexical marker [cat:  /  branch truth unevaluated", Muted);
    }

    if (anchor) {
        const auto* domain = map_.Anchor(anchor->domain);
        if (domain && (graph_.At(domain->vertex).pointer == "/lists/colors" || graph_.At(domain->vertex).pointer == "/lists/patterns")) {
            section("SHARED DOMAIN");
            if (anchor->domain == view.node) add(Title(graph_.At(anchor->domain)) + "  /  canonical domain", Accent);
            else vertex(Title(graph_.At(anchor->domain)) + "  /  canonical reference", anchor->domain);
            add(graph_.At(anchor->domain).id, Ink);
        }
        section("OPTIONS  /  " + std::to_string(anchor->options.size()));
        for (const auto option : anchor->options) vertex(Title(graph_.At(option)), option);
    }
    if (showImported && view.relation == NoItem && !selected.relations.empty()) {
        section("IMPORTED RELATIONS  /  " + std::to_string(selected.relations.size()));
        for (const auto index : selected.relations) relationRow(index);
    }
    if (selected.type != "array" && selected.type != "object" && selected.type != "root") {
        section("SOURCE VALUE  /  " + selected.type);
        add(selected.value.empty() ? "\"\"" : selected.value, Ink);
    }
    section("ORIGINAL STRUCTURE");
    if (selected.parent) vertex("Parent  /  " + Title(graph_.At(*selected.parent)), *selected.parent, Highlight);
    for (const auto child : selected.children) vertex(Title(graph_.At(child)), child);
    if (!showImported) return;
    bool childHeading = false;
    for (const auto child : selected.children) {
        for (const auto index : graph_.At(child).relations) {
            if (graph_.edges[index].from != child) continue;
            if (!childHeading) {
                section("IMPORTED RELATIONS DECLARED BY SOURCE FIELDS");
                childHeading = true;
            }
            relationRow(index);
        }
    }
}

std::optional<Action> Renderer::Target(pxPoint point) const {
    for (const auto& hit : std::views::reverse(hits_)) {
        if (point.x >= hit.x && point.x < hit.x + hit.width && point.y >= hit.y && point.y < hit.y + hit.height) {
            return hit.action;
        }
    }
    return std::nullopt;
}

std::optional<pxPoint> Renderer::ControlPoint(Action action) const {
    for (const auto& hit : std::views::reverse(hits_)) {
        if (hit.action == action) return pxPoint{hit.x + hit.width / 2, hit.y + hit.height / 2};
    }
    return std::nullopt;
}

void Renderer::DrawPanel(const SemanticBrowser& browser, pixie::FramebufferSize size, const ManualEditor* manual) {
    const int panelTop = manual ? 192 : 151;
    constexpr int rowHeight = 22;
    const auto panel = PanelWidth(size.width);
    const auto left = size.width - panel;
    Rect(left, 0, panel, size.height, {18, 26, 39});
    Rect(left, 0, 1, size.height, {48, 63, 82});
    Button("Back", left + 20, 22, 63, {ActionKind::Back}, browser.CanGoBack());
    Button("Overview", left + 89, 22, 89, {ActionKind::Overview});
    Button("Source tree", left + 184, 22, 103, {ActionKind::Raw});
    const auto& view = browser.View();
    const auto nodeValid = view.node != NoItem;
    const auto* macro = view.macro == NoItem ? nullptr : &map_.Macros().at(view.macro);
    const auto title = manual && manual->Inspected() ? std::string("Authored relation") :
        manual && manual->Library() ? std::string("Authored links") :
        nodeValid ? Title(graph_.At(view.node)) : macro ? macro->label : "Semantic explorer";
    const auto accent = macro ? RegionColors[view.macro] : Accent;
    // Large source strings belong to the value section rather than the panel heading.
    Label(nodeValid && title.size() > 38 ? graph_.At(view.node).kind + " inspector" : title, left + 22, 67, 24, Ink);
    if (nodeValid && view.axis != NoItem && view.axis != view.node) {
        const auto& axis = graph_.At(view.axis);
        const auto text = "Axis  /  " + Title(axis);
        Label(text, left + 23, 106, 14, accent);
        hits_.push_back({static_cast<double>(left + 22), 102, static_cast<double>(panel - 44), 22, {ActionKind::Select, view.axis}});
    } else if (nodeValid && macro) {
        Label(macro->label + "  /  " + macro->groups[view.group].label, left + 23, 106, 14, accent);
    } else if (macro) {
        Label("Choose a subdomain to reveal its axes", left + 23, 106, 14, accent);
    } else {
        Label(nodeValid ? "Original JSON hierarchy" : "Browse by meaning or inspect the source tree", left + 23, 106, 14, accent);
    }
    if (manual) {
        const auto filter = manual->Filter();
        Button(filter == LinkFilter::Both ? "[Both]" : "Both", left + 20, 143, 58, {ActionKind::ManualBoth});
        Button(filter == LinkFilter::Imported ? "[Imported]" : "Imported", left + 83, 143, 83, {ActionKind::ManualImported});
        Button(filter == LinkFilter::Authored ? "[Authored]" : "Authored", left + 171, 143, 87, {ActionKind::ManualAuthored});
        Button("Links", left + panel - 61, 143, 55, {ActionKind::ManualLibrary});
    }
    Rect(left + 21, panelTop - 14, panel - 42, 1, {48, 63, 82});
    const auto visible = std::max(1, (size.height - panelTop - 13) / rowHeight);
    scrollLimit_ = std::max(0, static_cast<int>(rows_.size()) - visible);
    const auto scroll = std::min(browser.Scroll(), scrollLimit_);
    for (auto row = scroll; row < std::min(scroll + visible, static_cast<int>(rows_.size())); ++row) {
        const auto y = panelTop + (row - scroll) * rowHeight;
        const auto& info = rows_[row];
        if (info.action) {
            Rect(left + 17, y - 1, panel - 34, rowHeight - 2, {27, 39, 55});
            hits_.push_back({static_cast<double>(left + 17), static_cast<double>(y - 1),
                             static_cast<double>(panel - 34), rowHeight - 2, *info.action});
        }
        Label(info.text, left + 22, y, info.heading ? 13 : 14, info.color);
    }
    if (scrollLimit_ > 0) {
        const auto track = visible * rowHeight;
        const auto thumb = std::max(16.0, static_cast<double>(track) * visible / rows_.size());
        Rect(size.width - 7, panelTop, 2, track, {42, 56, 74});
        Rect(size.width - 7, panelTop + (track - thumb) * scroll / scrollLimit_, 2, thumb, accent);
    }
}

void Renderer::DrawMapLabels(const Navigation& navigation, const BrowseView& view, pixie::FramebufferSize size) {
    const auto viewport = navigation.Camera().Viewport();
    const auto project = [&](pxVec3 point) -> std::optional<pxPoint> {
        const auto position = navigation.Camera().WorldToScreen(point);
        if (position && position->pixel.x > 6 && position->pixel.x < viewport.width - 6 &&
            position->pixel.y > 118 && position->pixel.y < size.height - 61) return position->pixel;
        return std::nullopt;
    };
    for (std::size_t i = 0; i < map_.Macros().size(); ++i) {
        const auto& region = map_.Macros()[i];
        const auto& volume = region.placement.volume;
        const auto pixel = project({region.placement.position.x, volume.high.y - 2.1, volume.high.z});
        if (!pixel) continue;
        const auto width = font_->Measure(region.label, 15).x + 19;
        const auto x = std::clamp(pixel->x - width / 2, 5.0, std::max(5.0, viewport.width - width - 5));
        const auto y = pixel->y - 9;
        Rect(x, y, width, 23, i == view.macro ? pxColorRgba{38, 53, 73} : pxColorRgba{15, 24, 37});
        Label(region.label, x + 9, y + 2, 15, RegionColors[i]);
        hits_.push_back({x, y, width, 23, {ActionKind::Macro, i}});
    }

    if (view.macro != NoItem) {
        const auto& region = map_.Macros()[view.macro];
        for (std::size_t group = 0; group < region.groups.size(); ++group) {
            if (view.group != NoItem && view.group != group) continue;
            for (const auto vertex : region.groups[group].anchors) {
                if (const auto pixel = project(map_.Place(vertex).position)) {
                    Ring(*pixel, 6, RegionColors[view.macro]);
                    hits_.push_back({pixel->x - 10, pixel->y - 10, 20, 20, {ActionKind::Select, vertex}});
                }
            }
        }
    }
    if (view.node != NoItem) {
        if (const auto pixel = project(map_.Place(view.node).position)) Ring(*pixel, 11, Highlight);
    }
    if (highlighted_) {
        const auto& edge = *highlighted_;
        const auto color = RelationColor(edge.type);
        for (const auto endpoint : {edge.from, edge.to}) {
            if (const auto point = project(map_.Place(endpoint).position)) {
                Ring(*point, 10, color);
                hits_.push_back({point->x - 10, point->y - 10, 20, 20, {ActionKind::Select, endpoint}});
            }
        }
        const auto label = edge.authored ? "Authored  /  " + std::string(edge.directed ? "directed" : "undirected") : edge.type;
        Rect(19, size.height - 96, font_->Measure(label, 16).x + 28, 31, {30, 38, 51});
        Label(label, 33, size.height - 92, 16, color);
    }
}

void Renderer::UpdateOverlay(std::optional<HighlightedLink> highlight) {
    if (highlight == highlighted_) return;
    highlighted_ = std::move(highlight);
    relationMesh_.Destroy();
    if (!highlighted_) return;
    const auto& link = *highlighted_;
    const auto from = map_.Place(link.from).position;
    const auto to = map_.Place(link.to).position;
    auto apex = (from + to) * 0.5;
    apex.y += 4.2;
    apex.z += 8.5;
    if (link.from == link.to) apex.x += 3;
    pixie::Mesh3D mesh;
    Beam(mesh, from, apex, 0.17);
    Beam(mesh, apex, to, 0.17);
    if (link.authored && link.directed) {
        const auto backward = glm::normalize(apex - to);
        const auto side = glm::normalize(glm::cross(backward, pxVec3(0, 0, 1)));
        const auto base = to + backward * 2.5;
        Beam(mesh, to, base + side * 0.9, 0.18);
        Beam(mesh, to, base - side * 0.9, 0.18);
    }
    if (!relationMesh_.Create(mesh)) throw std::runtime_error("Cannot upload a selected relation");
}

void Renderer::Draw(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size,
                    const ManualEditor* manual) {
    const auto viewport = navigation.Camera().Viewport();
    const auto panel = PanelWidth(size.width);
    const auto& view = browser.View();
    const auto revision = manual ? manual->Revision() : NoItem;
    if (view != previousView_ || panel != previousWidth_ || revision != previousManualRevision_) {
        BuildPanel(view, panel, manual);
        std::optional<HighlightedLink> highlight;
        if (const auto* link = manual ? manual->Inspected() : nullptr) {
            const auto ends = manual->Overlay().Resolve(link->fields);
            if (ends.from && ends.to && manual->Filter() != LinkFilter::Imported) {
                highlight = HighlightedLink{*ends.from, *ends.to, "manual-link", true,
                                           link->fields.direction == LinkDirection::Directed};
            }
        } else if (view.relation != NoItem && (!manual || manual->Filter() != LinkFilter::Authored)) {
            const auto& edge = graph_.edges.at(view.relation);
            highlight = HighlightedLink{edge.from, edge.to, edge.type, false, true};
        }
        UpdateOverlay(std::move(highlight));
        previousView_ = view;
        previousWidth_ = panel;
        previousManualRevision_ = revision;
    }
    hits_.clear();
    glViewport(0, 0, viewport.width, viewport.height);
    glClearColor(0.038f, 0.058f, 0.084f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!meshRenderer_.Draw(navigation.Camera().MakeView(), draws_)) {
        throw std::runtime_error("Pixie rejected the semantic region pass");
    }
    if (relationMesh_.IsValid()) {
        const auto draw = DrawMesh(relationMesh_, ToMeshColor(RelationColor(highlighted_->type)));
        if (!meshRenderer_.Draw(navigation.Camera().MakeView(), std::span(&draw, 1))) {
            throw std::runtime_error("Pixie rejected the relation highlight");
        }
    }

    glViewport(0, 0, size.width, size.height);
    glDisable(GL_DEPTH_TEST);
    const pixie::View screen(pxMat4(1.0),
        glm::ortho(0.0, static_cast<double>(size.width), static_cast<double>(size.height), 0.0, -1.0, 1.0), size);
    DrawMapLabels(navigation, view, size);
    Rect(0, 0, viewport.width, 109, {14, 22, 34});
    Rect(0, 108, viewport.width, 1, {44, 57, 75});
    Label("Cat Girl Graph Explorer", 22, 20, 29, Ink);
    Label(std::to_string(graph_.nodes.size()) + " nodes  /  " + std::to_string(graph_.edges.size()) +
           " imported edges  /  " + std::to_string(graph_.dimensions.size()) + " dimensions", 24, 65, 15, Muted);
    if (manual) {
        const auto count = manual->Overlay().Writable() ? std::to_string(manual->Overlay().Links().size()) : "?";
        Label(count + (count == "1" ? " authored link" : " authored links") +
              (manual->Overlay().Pending() ? "  /  pending save" : ""), 24, 85, 14, Authored);
    }
    if (view.node != NoItem || view.macro != NoItem) {
        Button("Focus  F", viewport.width - 107, 31, 87, {ActionKind::Focus});
    }
    Rect(0, size.height - 47, viewport.width, 47, {14, 22, 34});
    Label("Right drag  Orbit   /   Middle drag  Pan   /   Wheel or W/S  Zoom   /   F  Focus   /   Home  Reset",
          21, size.height - 33, 14, Muted);
    DrawPanel(browser, size, manual);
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
