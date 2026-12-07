#include "Renderer.hpp"
#include "SceneGeometry.hpp"
#include "ClusterLayout.hpp"
#include "SemanticRegions.hpp"
#include "WeightedPilot.hpp"
#include "Connections.hpp"
#include "DrawSimulation.hpp"

#include <pixie/render/gl/Gl.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <format>
#include <numeric>
#include <map>
#include <ranges>
#include <set>
#include <stdexcept>

namespace explorer {
namespace {
using TraceClock = std::chrono::steady_clock;

double TraceElapsed(TraceClock::time_point since) {
    return std::chrono::duration<double, std::milli>(TraceClock::now() - since).count();
}

std::vector<Placement> ArrangeForRender(const Graph& graph, pixie::FramebufferSize viewport,
                                        ScaleRenderTrace* trace, bool connected) {
    const auto start = TraceClock::now();
    auto layout = connected ? ArrangeConnected(graph, viewport, OverviewTopInset, OverviewBottomInset) : Arrange(graph);
    if (trace) trace->layoutMs = TraceElapsed(start);
    return layout;
}

const pxColorRgba Ink{231, 238, 248};
const pxColorRgba Muted{160, 176, 198};
const pxColorRgba Accent{120, 224, 221};
const pxColorRgba Highlight{255, 211, 118};
const pxColorRgba Authored{250, 135, 205};
const pxColorRgba Alert{252, 159, 134};

constexpr std::array<std::string_view, 4> DrawLabels{"Unevaluated", "Blocked", "Eligible", "Chosen"};
const std::array<pxColorRgba, 4> DrawColors{{{148, 153, 162}, {255, 106, 120}, {255, 216, 91}, {106, 238, 155}}};

pxColorRgba RuleColor(OptionState state, bool selected = false) {
    if (state == OptionState::Blocked) return {248, 103, 117};
    if (state == OptionState::Inapplicable) return {147, 157, 178};
    if (state == OptionState::Unknown) return {249, 194, 111};
    return selected ? pxColorRgba{231, 244, 189} : pxColorRgba{121, 226, 150};
}
const std::array<pxColorRgba, 8> RegionColors{{
    {119, 217, 211}, {188, 163, 252}, {135, 199, 255}, {137, 223, 179},
    {252, 190, 121}, {250, 155, 166}, {248, 170, 228}, {180, 205, 148}
}};

pxColorRgba MacroColor(std::size_t index) {
    return RegionColors[index % RegionColors.size()];
}

pxColorRgba SourceLabelColor(std::size_t index) {
    const std::array<pxColorRgba, 3> historic{{{95, 221, 212}, {240, 168, 109}, {176, 154, 247}}};
    return index < historic.size() ? historic[index] : MacroColor(index);
}

std::string RegionTitle(const Graph& graph, Vertex vertex) {
    const auto& node = graph.At(vertex);
    if (node.id == "catalog#/k:vars") return "Variables";
    if (node.id == "prefabs#/k:prefabs") return "Prefab entries";
    auto title = node.label;
    if (node.depth == 3 && node.parent && std::ranges::any_of(graph.At(*node.parent).children, [&](Vertex sibling) {
        return sibling != vertex && graph.At(sibling).label == title;
    })) {
        title = node.sourceId.empty() ? node.pointer.substr(node.pointer.find_last_of('/') + 1) : node.sourceId;
    }
    if (!title.empty() && title.front() >= 'a' && title.front() <= 'z') title.front() -= 'a' - 'A';
    return title;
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

std::string_view InspectionDirection(const SceneHierarchy& hierarchy, Vertex selected, Vertex from, Vertex to, bool directed) {
    if (!directed) return "Undirected";
    if (selected != NoItem) {
        if (from == selected && to == selected) return "Incoming and outgoing";
        if (to == selected) return "Incoming";
        if (from == selected) return "Outgoing";
        const auto inFold = [&](Vertex vertex) {
            return vertex != NoItem && hierarchy.Representative(vertex) == selected;
        };
        if (inFold(to) && inFold(from)) return "Directed within fold";
        if (inFold(to)) return "Incoming to fold";
        if (inFold(from)) return "Outgoing from fold";
    }
    return "Directed";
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

std::string FitLabel(pixie::Font& font, std::string_view text, double width, int size) {
    if (font.Measure(text, size).x <= width) return std::string(text);
    constexpr std::string_view suffix = "...";
    const auto prefixWidth = width - font.Measure(suffix, size).x;
    std::size_t end = 0;
    while (end < text.size()) {
        const auto next = std::min(text.size(), end + Utf8Length(static_cast<unsigned char>(text[end])));
        if (font.Measure(text.substr(0, next), size).x > prefixWidth) break;
        end = next;
    }
    return std::string(text.substr(0, end)).append(suffix);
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

pxVec3f ToMeshColor(pxColorRgba color) {
    return {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f};
}

pxVec3f SourceColor(std::size_t index) {
    constexpr std::array<pxVec3f, 3> historic{{{0.16f, 0.73f, 0.67f},
                                               {0.86f, 0.44f, 0.22f},
                                               {0.46f, 0.29f, 0.82f}}};
    return index < historic.size() ? historic[index] : ToMeshColor(MacroColor(index));
}

void ScaleRenderTrace::ResetFrame() {
    markersBuildMs = markersUploadMs = hierarchyBuildMs = hierarchyUploadMs = 0;
    linksFilterMs = linksBuildMs = linksUploadMs = prepareMs = submit3dMs = submitUiMs = 0;
    rebuiltTriangles = uploadedBytes = uploadedBatches = visitedBatches = changedRepresentatives = 0;
}

bool NodeSelection::Update(const Graph& graph, Vertex selected, const ManualEditor* manual) {
    const auto revision = manual ? manual->Revision() : NoItem;
    if (selected == selected_ && (selected == NoItem || (manual == manual_ && revision == manualRevision_))) return false;
    selected_ = selected;
    manual_ = manual;
    manualRevision_ = revision;
    if (selected == NoItem) {
        roles_.clear();
        return true;
    }

    roles_.assign(graph.nodes.size(), 0u);
    const auto& node = graph.At(selected);
    roles_[selected] = Selected;
    const auto addNeighbor = [&](Vertex other) {
        if (other != selected) roles_[other] |= Neighbor;
    };
    for (const auto index : node.relations) {
        const auto& edge = graph.edges.at(index);
        addNeighbor(edge.from == selected ? edge.to : edge.from);
    }
    for (const auto child : node.children) addNeighbor(child);
    for (auto parent = node.parent; parent; parent = graph.At(*parent).parent) roles_[*parent] |= Ancestor;
    if (manual) {
        const auto& overlay = manual->Overlay();
        for (const auto index : overlay.Incident(selected)) {
            const auto pair = overlay.Resolve(overlay.Links().at(index).fields);
            if (pair.from && pair.to) addNeighbor(*pair.from == selected ? *pair.to : *pair.from);
        }
    }
    return true;
}

Renderer::Renderer(const Graph& graph, const SemanticMap& map, pixie::FramebufferSize viewport,
                   ScaleRenderTrace* trace, bool referenceLayout, std::filesystem::path clusterPath)
    : graph_(graph), map_(map), trace_(trace), connected_(!referenceLayout),
      layout_(ArrangeForRender(graph, viewport, trace, connected_)),
      derivedCount_(std::ranges::count_if(graph.edges, [](const Edge& edge) { return edge.derivation.has_value(); })) {
    if (connected_ && !trace_) clusterLayout_ = std::make_unique<ClusterLayout>(graph_, layout_, std::move(clusterPath));
    std::string error;
    const auto* windowsRoot = std::getenv("WINDIR");
    if (!windowsRoot) throw std::runtime_error("Cannot locate the Windows font directory");
    font_ = pixie::Font::Load(std::filesystem::path(windowsRoot) / "Fonts/segoeui.ttf", error);
    if (!font_) throw std::runtime_error("Cannot load Segoe UI: " + error);
    if (!meshRenderer_.Create(256) || !shapes_.Create() || !sprites_.Create()) {
        throw std::runtime_error("Cannot create the Pixie rendering passes");
    }
    if (connected_) regions_ = std::make_unique<SemanticRegions>(graph_);
    const auto colors = regions_ ? regions_->MarkerColors() : std::span<const pxVec3f>{};
    geometry_ = std::make_unique<SceneGeometry>(graph_, map_, layout_, trace_, colors);
    previousHierarchyRevision_ = 0;
}

Navigation Renderer::MakeNavigation() const {
    const auto bounds = connected_ ? std::optional{Place(graph_.root).volume} : std::nullopt;
    return Navigation(bounds, OverviewTopInset, OverviewBottomInset);
}

void Renderer::ResetNavigation(Navigation& navigation) const {
    navigation.ResetOverview(connected_ ? std::optional{Place(graph_.root).volume} : std::nullopt);
}

Renderer::~Renderer() {
    selectionVolume_.Destroy();
    geometry_.reset();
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

void Renderer::Button(std::string_view label, double x, double y, double width, Action action, bool enabled, bool active) {
    Rect(x, y, width, 29, active ? pxColorRgba{37, 69, 87} :
        enabled ? pxColorRgba{31, 47, 65} : pxColorRgba{20, 29, 42});
    Label(label, x + 10, y + 4, 14, active ? Accent : enabled ? Ink : Muted);
    if (enabled) hits_.push_back({x, y, width, 29, action});
}

void Renderer::BuildEditableConnectionsPanel(const SemanticBrowser& browser, int width) {
    const auto& model = *connections_;
    const auto source = model.Source();
    const auto add = [&](std::string_view value, pxColorRgba color, std::optional<Action> action = {}, bool heading = false) {
        for (const auto line : Wrap(*font_, value, std::max(65, width - 54)))
            rows_.push_back({std::string(line), color, action, heading});
    };
    const auto button = [&](std::string_view label, ActionKind kind, std::size_t index = NoItem) {
        add(label, Accent, Action{kind, index});
    };
    const auto heading = [&](std::string_view title) { add(title, Muted, {}, true); };
    const auto text = [](const SceneJson& row, const char* key) { return row.at(key).get<std::string>(); };
    const auto reasonTitle = [](std::string code) {
        if (code == "catalog-relation-read-only") return std::string("Catalog relation is read-only");
        if (code == "protected-catalog-relation") return std::string("Protected catalog relation");
        if (code == "activity-hands-occupied-by-pose") return std::string("Hands occupied by the current pose");
        if (code == "saved-preference") return std::string("Saved preference can be edited");
        std::ranges::replace(code, '-', ' ');
        if (!code.empty() && code.front() >= 'a' && code.front() <= 'z') code.front() -= 'a' - 'A';
        return code;
    };
    if (!model.Feedback().empty()) add(model.Feedback(), model.ReadOnly() || model.ReloadRequired() ? Alert : Ink);
    if (model.ReadOnly() || model.ReloadRequired() || browser.ToolsVisible())
        button("Reload saved preferences", ActionKind::ConnectionsReload);
    if (model.ReadOnly()) return;
    if (browser.View().node != NoItem && browser.View().node != source && !model.Link())
        button("Use selected node as source", ActionKind::ConnectionsOpen);

    if (const auto* link = model.Link()) {
        const auto weight = link->at("weight");
        const auto saved = link->at("origin") == "override";
        for (const auto* key : {"from", "to"}) {
            const auto id = text(*link, key);
            if (const auto found = graph_.ids.find(id); found != graph_.ids.end()) {
                const auto label = std::string(key == std::string_view("from") ? "From   " : "To     ") +
                    Title(graph_.At(found->second));
                button(FitLabel(*font_, label, width - 55, 14), ActionKind::ConnectionsEndpoint, found->second);
            }
        }
        const auto direction = text(*link, "direction");
        const auto scope = link->at("scope").is_null() ? std::string("no preference scope") : text(*link, "scope");
        add(text(*link, "type") + "  /  " + direction + "  /  " + scope, Ink);
        if (saved && weight.is_number()) {
            const auto value = weight.get<double>();
            add(value == 0.0 ? "Current weight   0  (reviewed)" :
                std::format("Current weight   {:+.4g}  (reviewed)", value), Ink);
        } else {
            add("Current weight   Unreviewed", Muted);
        }

        if (model.CanPreview()) {
            heading(saved ? "Proposed weight" : "Set weight");
            rows_.push_back({{}, Ink, {}, false, true});
            button("Weight   " + model.Weight() + (model.Field() == ConnectionField::Weight ? "|" : ""),
                   ActionKind::ConnectionsWeight);
            if (!model.ProposedWeight()) add("Enter a number from -1 to +1", Alert);
            if (!model.ReloadRequired()) button("Preview", ActionKind::ConnectionsPreview);
            if (model.CanSave()) {
                const auto& preview = model.Result().at("preview");
                const auto& before = preview.at("before");
                const auto& after = preview.at("after");
                const auto oldScore = before.at("score").get<double>();
                const auto newScore = after.at("score").get<double>();
                heading("Engine score preview");
                add(std::format("Score {:.4f} to {:.4f}   ({:+.4f})", oldScore, newScore, newScore - oldScore), Ink);
                add(std::format("Affinity {:.4f} to {:.4f}", before.at("positiveAffinity").get<double>(),
                                after.at("positiveAffinity").get<double>()), Muted);
                add(std::format("Penalty {:.4f} to {:.4f}", before.at("penalty").get<double>(),
                                after.at("penalty").get<double>()), Muted);
                add("Contributions " + before.at("contributionCount").dump() + " to " +
                    after.at("contributionCount").dump(), Muted);
                button("Save", ActionKind::ConnectionsSave);
            } else if (!model.Result().is_null()) {
                for (const auto& reason : model.Result().at("reasons"))
                    add(reasonTitle(text(reason, "code")), Alert);
            }
            button("Cancel", ActionKind::ConnectionsCancel);
        } else if (model.ConfirmingRemove()) {
            add("Reset this preference to unreviewed?", Alert);
            button("Confirm reset", ActionKind::ConnectionsConfirmRemove);
            button("Cancel", ActionKind::ConnectionsCancel);
        } else {
            if (model.CanStartWeightEdit() && !model.ReloadRequired())
                button(saved ? "Edit weight" : "Set weight", ActionKind::ConnectionsEditWeight);
            if (model.CanRemove() && !model.ReloadRequired())
                button("Remove preference", ActionKind::ConnectionsRemove);
            if (!saved || !model.CanStartWeightEdit()) {
                for (const auto& reason : link->at("reasons"))
                    add(reasonTitle(text(reason, "code")), Alert);
            }
            button("Back to connections", ActionKind::ConnectionsCancel);
        }
        button(model.Details() ? "Hide details" : "Show details", ActionKind::ConnectionsDetails);
        if (model.Details()) {
            heading("Canonical endpoints");
            add(text(*link, "from"), Muted);
            add(text(*link, "to"), Muted);
            add("Origin   " + text(*link, "origin") + "  /  " + text(*link, "eligibility"), Muted);
            for (const auto& type : link->at("importedTypes")) add("Catalog type   " + type.get<std::string>(), Muted);
            const auto& reasonSource = model.Result().is_null() ? *link : model.Result();
            for (const auto& reason : reasonSource.at("reasons"))
                add(text(reason, "owner") + " / " + text(reason, "field") + " / " + text(reason, "code"), Muted);
            if (model.CanSave()) {
                const auto& preview = model.Result().at("preview");
                for (const auto* side : {"before", "after"}) {
                    const auto& breakdown = preview.at(side);
                    heading(side == std::string_view("before") ? "Before contributions" : "After contributions");
                    add("Maximum negative " + breakdown.at("maximumNegative").dump() + " / Remaining squares " +
                        breakdown.at("remainingSquares").dump(), Muted);
                    for (const auto& term : breakdown.at("contributions")) {
                        add(text(term, "fromOwner") + " to " + text(term, "toOwner") + "  /  weight " +
                            term.at("weight").dump(), Muted);
                        add(text(term, "dimension"), Muted);
                    }
                }
            }
        }
        return;
    }

    button(model.Relations() ? "Add connection" : "Existing connections", ActionKind::ConnectionsView);
    if (browser.ToolsVisible()) {
        if (model.ActorCount() > 1) button("Context actor   " + model.Actor(), ActionKind::ConnectionsActor);
        button("Type   " + (model.Type().empty() ? "Any" : model.Type()) +
               (model.Field() == ConnectionField::Type ? "|" : ""), ActionKind::ConnectionsType);
        button("Direction   " + std::string(model.Direction()), ActionKind::ConnectionsDirection);
        button("Scope   " + std::string(model.Scope().empty() ? "Any" : model.Scope()), ActionKind::ConnectionsScope);
    }
    const auto& page = model.Page();
    if (page.is_null() || page.at("status") != "ok") return;
    if (!model.Relations()) {
        heading("Choose a destination");
        if (!model.Axis().empty()) button("All categories", ActionKind::ConnectionsAxis);
        if (model.Groups()) {
            add("Search by destination name or browse categories.", Muted);
            button(model.CategoriesVisible() ? "Hide categories" : "Browse categories", ActionKind::ConnectionsCategories);
            if (model.CategoriesVisible()) {
                const auto& groups = page.at("groups");
                for (std::size_t i = 0; i < groups.size(); ++i) {
                    if (!groups[i].at("axis").is_null())
                        button(text(groups[i], "label") + "  /  " + groups[i].at("count").dump(), ActionKind::ConnectionsAxis, i);
                }
            }
            return;
        }
    }
    const auto& rows = page.at("rows");
    const auto rowLabel = [&](const SceneJson& row) {
        const auto direction = text(row, "direction");
        const auto arrow = direction == "incoming" ? "<- " : direction == "undirected" ? "- " : "-> ";
        const auto state = row.at("weight").is_number() ? "reviewed " + row.at("weight").dump() :
            text(row, model.Relations() ? "type" : "eligibility");
        return FitLabel(*font_, std::string(arrow) + text(row, "label") + "  /  " + state, width - 55, 14);
    };
    if (model.Relations()) {
        const auto list = [&](std::string_view title, const auto& matches) {
            bool started = false;
            for (std::size_t i = 0; i < rows.size(); ++i) {
                if (!matches(rows[i])) continue;
                if (!started) heading(title);
                started = true;
                button(rowLabel(rows[i]), ActionKind::ConnectionsCandidate, i);
            }
            return started;
        };
        const auto reviewed = list("Reviewed preferences", [](const SceneJson& row) { return row.at("origin") == "override"; });
        const auto catalog = list("Catalog connections", [](const SceneJson& row) {
            return row.at("origin") == "imported" && row.at("type") != "contains";
        });
        if (browser.ToolsVisible()) list("Structural fields", [](const SceneJson& row) { return row.at("type") == "contains"; });
        else if (!reviewed && !catalog && !rows.empty()) add("Structural fields are available in Tools.", Muted);
    } else {
        for (std::size_t i = 0; i < rows.size(); ++i) button(rowLabel(rows[i]), ActionKind::ConnectionsCandidate, i);
    }
    if (rows.empty()) add("No matching connections", Muted);
    const auto offset = page.at("offset").get<std::size_t>();
    if (offset || !page.at("nextOffset").is_null()) {
        add(std::format("{}-{} of {}", offset + 1, offset + rows.size(), page.at("total").get<std::size_t>()), Muted);
        if (offset) button("Previous page", ActionKind::ConnectionsPage, offset >= model.PageCapacity() ? offset - model.PageCapacity() : 0);
        if (!page.at("nextOffset").is_null())
            button("Next page", ActionKind::ConnectionsPage, page.at("nextOffset").get<std::size_t>());
    }
}

void Renderer::BuildConnectionsPanel(const SemanticBrowser& browser, int width) {
    if constexpr (ConnectionWeightEditingAvailable) {
        BuildEditableConnectionsPanel(browser, width);
        return;
    }
    const auto& model = *connections_;
    const auto source = model.Source();
    const auto add = [&](std::string_view value, pxColorRgba color, std::optional<Action> action = {}, bool head = false) {
        for (const auto line : Wrap(*font_, value, std::max(65, width - 54)))
            rows_.push_back({std::string(line), color, action, head});
    };
    const auto control = [&](std::string text, ActionKind kind, std::size_t index = NoItem) {
        add(text, Accent, Action{kind, index});
    };
    const auto section = [&](std::string_view label) { add(label, Muted, {}, true); };
    const auto text = [](const SceneJson& row, const char* key) { return row.at(key).get<std::string>(); };
    const auto display = [&](const SceneJson& row, const char* key) {
        const auto& id = row.at(key);
        const auto found = graph_.ids.find(id.get_ref<const std::string&>());
        return found == graph_.ids.end() ? id.get<std::string>() : Title(graph_.At(found->second));
    };
    const auto rowText = [&](const SceneJson& row) {
        const auto direction = text(row, "direction");
        const auto arrow = direction == "incoming" ? "<- " : direction == "undirected" ? "- " : "-> ";
        const auto type = text(row, "type");
        if (type == "contains") return std::string(arrow) + text(row, "label") + "  /  structural  /  read-only";
        const auto eligibility = text(row, "eligibility");
        const auto origin = row.at("origin") == "available" && eligibility != "eligible" ?
            "unreviewed" : text(row, "origin");
        return std::string(arrow) + text(row, "label") + "  /  " + origin + "  /  " + type + "  /  " + eligibility;
    };
    const auto reasons = [&](const SceneJson& row) {
        for (const auto& reason : row.at("reasons")) {
            add(text(reason, "owner") + " / " + text(reason, "field") + " / " + text(reason, "code"), Alert);
        }
    };
    const auto field = [&](std::string label, const std::string& value, ConnectionField field, ActionKind kind) {
        control(std::move(label) + "  /  " + (value.empty() && model.Field() != field ? "Any" : value) +
            (model.Field() == field ? "|" : ""), kind);
    };
    if (!model.Feedback().empty()) add(model.Feedback(), model.ReadOnly() ? Alert : Ink);
    if (browser.View().node != NoItem && browser.View().node != source)
        control("Use selected node as source", ActionKind::ConnectionsOpen);
    if (browser.ToolsVisible()) {
        section("Connection tools");
        control("Reload saved preferences", ActionKind::ConnectionsReload);
        if (!model.ReadOnly() && !model.Link()) {
            if (model.ActorCount() > 1) control("Context actor  /  " + model.Actor(), ActionKind::ConnectionsActor);
            add("Source owner  /  " + model.Owner(), Muted);
            field("Relation type", model.Type(), ConnectionField::Type, ActionKind::ConnectionsType);
            control("Direction  /  " + std::string(model.Direction()), ActionKind::ConnectionsDirection);
            control("Scope  /  " + std::string(model.Scope().empty() ? "Any" : model.Scope()), ActionKind::ConnectionsScope);
        }
        for (const auto index : graph_.At(source).relations | std::views::take(4)) {
            const auto& edge = graph_.edges.at(index);
            const auto other = source == edge.from ? edge.to : edge.from;
            const auto arrow = !edge.directed ? "- " : source == edge.from ? "-> " : "<- ";
            add(std::string(arrow) + Title(graph_.At(other)) + "  /  " + edge.type, RelationColor(edge.type),
                Action{ActionKind::ConnectionsImported, index});
        }
    }
    if (model.ReadOnly()) return;
    if (const auto* link = model.Link()) {
        section(rowText(*link));
        add("Type " + text(*link, "type") + "  /  scope " +
            (link->at("scope").is_null() ? std::string("none") : text(*link, "scope")) +
            "  /  " + text(*link, "direction"), Ink);
        for (const auto* key : {"from", "to"}) {
            const auto found = graph_.ids.find(text(*link, key));
            if (found != graph_.ids.end())
                control(std::string(key == std::string_view("from") ? "From  /  " : "To  /  ") +
                        display(*link, key), ActionKind::ConnectionsEndpoint, found->second);
            add(text(*link, key), Muted);
        }
        for (const auto& type : link->at("importedTypes")) add("Imported type  /  " + type.get<std::string>(), Muted);
        reasons(*link);
        if (!link->at("weight").is_null()) add("Saved weight  /  " + link->at("weight").dump(), Ink);
        if (model.CanPreview()) {
            control("Initial weight [-1, +1]  /  " + model.Weight() +
                (model.Field() == ConnectionField::Weight ? "|" : ""), ActionKind::ConnectionsWeight);
            control("Preview preference", ActionKind::ConnectionsPreview);
        }
        if (model.CanSave()) {
            const auto& preview = model.Result().at("preview");
            add(std::format("Score {:.4f} to {:.4f}", preview.at("before").at("score").get<double>(),
                            preview.at("after").at("score").get<double>()), Ink);
            control("Save preference", ActionKind::ConnectionsSave);
        }
        if (model.CanRemove() && !model.ConfirmingRemove())
            control("Remove preference", ActionKind::ConnectionsRemove);
        if (model.ConfirmingRemove()) {
            add("Remove this saved preference?", Alert);
            control("Confirm removal", ActionKind::ConnectionsConfirmRemove);
        }
        control(model.CanPreview() || model.ConfirmingRemove() ? "Cancel" : "Back to results", ActionKind::ConnectionsCancel);
        return;
    }
    section(model.Relations() ? "Existing connections" : "Add connection");
    control(model.Relations() ? "Add connection" : "Existing connections", ActionKind::ConnectionsView);
    const auto& page = model.Page();
    if (page.is_null() || page.at("status") != "ok") return;
    if (!model.Axis().empty()) {
        const auto id = graph_.ids.find(model.Axis());
        add("Category  /  " + (id == graph_.ids.end() ? model.Axis() : Title(graph_.At(id->second))), Ink);
        control("All categories", ActionKind::ConnectionsAxis);
    }
    if (model.Groups()) {
        const auto& groups = page.at("groups");
        for (std::size_t i = 0; i < groups.size(); ++i) {
            if (groups[i].at("axis").is_null()) continue;
            control(text(groups[i], "label") + "  /  " + groups[i].at("count").dump(), ActionKind::ConnectionsAxis, i);
        }
        if (groups.empty()) add("No matching categories", Muted);
        return;
    }
    const auto& rows = page.at("rows");
    const auto offset = page.at("offset").get<std::size_t>();
    add(rows.empty() ? "No matching connections" : std::format("{}-{} of {}", offset + 1, offset + rows.size(),
        page.at("total").get<std::size_t>()), Ink);
    if (offset) control("Previous page", ActionKind::ConnectionsPage, offset > 8 ? offset - 8 : 0);
    if (!page.at("nextOffset").is_null())
        control("Next page", ActionKind::ConnectionsPage, page.at("nextOffset").get<std::size_t>());
    for (std::size_t i = 0; i < rows.size(); ++i)
        control(rowText(rows[i]), ActionKind::ConnectionsCandidate, i);
}

bool Renderer::DrawInspectorActive(const SemanticBrowser& browser) const {
    return drawSimulation_ && drawOpen_ && browser.Tab() == SidebarTab::Calibrate;
}

bool Renderer::DrawInspectorOpen(const SemanticBrowser& browser) const {
    return DrawInspectorActive(browser) && !browser.KeywordsVisible();
}

void Renderer::BuildDrawPanel(int width) {
    const auto& model = *drawSimulation_;
    const auto add = [&](std::string_view text, pxColorRgba color, std::optional<Action> action = {}, bool heading = false) {
        for (const auto line : Wrap(*font_, text, std::max(65, width - 54)))
            rows_.push_back({std::string(line), color, action, heading});
    };
    const auto control = [&](std::string_view title, ActionKind kind, std::size_t index = NoItem) {
        add(title, Accent, Action{kind, index});
    };
    const auto domainName = [&](const DrawDomain& domain) {
        const auto& axis = *domain.dimension;
        return std::format("{} / {} / {} choices", domain.owner == "$scene" ? "Scene" : "Actor " + domain.owner,
                           Title(graph_.At(axis.axis)), domain.Size());
    };
    if (model.Domains().empty()) {
        add("The active scene has no supported draw domain.", Muted);
        return;
    }
    control("Domain  /  " + domainName(model.Domains()[model.DomainIndex()]), ActionKind::DrawDomains);
    if (model.ChooseDomain()) {
        add("Choose one field. The Engine supports up to 64 alternatives per draw.", Muted);
        for (std::size_t i = 0; i < model.Domains().size(); ++i) {
            const auto& domain = model.Domains()[i];
            if (domain.Size() > DrawSimulation::MaxChoices) add(domainName(domain) + " / exceeds limit", Muted);
            else control(domainName(domain), ActionKind::DrawDomain, i);
        }
        return;
    }
    control("Seed  /  " + model.Seed() + (model.EditingSeed() ? "|" : ""), ActionKind::DrawSeed);
    control("Temperature  /  " + std::string(model.Temperature()), ActionKind::DrawTemperature);
    control(model.HasResult() ? "Repeat draw" : "Run draw", ActionKind::DrawRun);
    if (model.HasResult()) control("Clear draw", ActionKind::DrawClear);
    if (!model.Feedback().empty()) add(model.Feedback(), Alert);
    if (!model.HasResult()) {
        add("The sampler varies one field in the active scene using saved weights.", Muted);
        return;
    }

    const auto& result = model.Result();
    const auto& alternatives = result.at("candidates");
    const auto& draws = result.at("sampling").at("draws");
    const auto winner = draws.empty() ? SceneJson{} : draws.front().at("id");
    const auto candidateName = [&](const SceneJson& row) -> std::string {
        const auto& value = row.at("assignments").front().at("value");
        return value.is_null() ? "No selection" : Title(graph_.At(EngineVertex(graph_, value)));
    };
    const auto why = [&](const SceneJson& reasons) {
        for (const auto& row : reasons)
            add(std::format("{} / {} / {}", row.at("owner").get<std::string>(), row.at("field").get<std::string>(),
                            row.at("code").get<std::string>()), Muted);
    };
    if (winner.is_null()) {
        add(result.at("status") == "UNSAT" ? "No draw. All alternatives are blocked." :
            "No draw. The Engine could not resolve the entire domain.", Alert);
    } else {
        const auto selected = std::ranges::find_if(alternatives, [&](const auto& row) { return row.at("id") == winner; });
        add(std::format("Drawn  /  {}  /  {:.2f}%", candidateName(*selected), selected->at("probability").get<double>() * 100.0),
            DrawColors[static_cast<std::size_t>(DrawConnectionState::Chosen)], {}, true);
    }
    const auto& revision = result.at("preferenceRevision");
    add(revision.is_null() ? "Preferences  /  none saved" : "Preferences  /  " + revision.get<std::string>(), Muted);

    const auto linkName = [&](const DrawConnection& link) {
        const auto symbol = link.importedEdge && !graph_.edges[*link.importedEdge].directed ? " <-> " : " > ";
        return Title(graph_.At(link.from)) + symbol + Title(graph_.At(link.to));
    };
    const auto linkRow = [&](std::size_t i, DrawConnectionState state) {
        const auto& link = model.Links()[i];
        const auto color = static_cast<std::size_t>(state);
        auto label = std::string(DrawLabels[color]) + " / " + linkName(link);
        if (link.weight) label += std::format(" / {:+.4g}", *link.weight);
        add(label, DrawColors[color], Action{ActionKind::DrawConnection, i});
    };
    if (model.Connection() != NoItem) {
        control("Back to results", ActionKind::DrawConnection);
        const auto& link = model.Links().at(model.Connection());
        const auto color = static_cast<std::size_t>(link.state);
        add(linkName(link), DrawColors[color], {}, true);
        control("Focus source  /  " + Title(graph_.At(link.from)), ActionKind::DrawFocus, link.from);
        control("Focus destination  /  " + Title(graph_.At(link.to)), ActionKind::DrawFocus, link.to);
        if (link.importedEdge) {
            const auto& edge = graph_.edges[*link.importedEdge];
            add("Catalog relation  /  " + edge.type, Muted);
        } else {
            add(std::format("Saved weight {:+.4g}  /  {}  /  {} > {}", *link.weight, link.scope, link.fromOwner, link.toOwner), Ink);
        }
        if (link.matches.empty()) add("No contribution or pair restriction was reported for this connection.", Muted);
        for (const auto& match : link.matches) {
            const auto state = static_cast<std::size_t>(match.state);
            add(std::string(DrawLabels[state]) + " / " + candidateName(alternatives[match.alternative]), DrawColors[state]);
            if (match.state == DrawConnectionState::Blocked) why(match.reasons);
        }
        return;
    }

    control(model.ShowAlternatives() ? "Inspect connections" : std::format("Inspect alternatives ({})", alternatives.size()),
            ActionKind::DrawAlternatives);
    if (model.ShowAlternatives()) {
        const auto candidateRow = [&](std::size_t i) {
            const auto& row = alternatives[i];
            const bool picked = row.at("id") == winner;
            const auto status = row.at("status").get<std::string>();
            const auto color = picked ? DrawConnectionState::Chosen : status == "blocked" ? DrawConnectionState::Blocked :
                status == "eligible" ? DrawConnectionState::Eligible : DrawConnectionState::Unevaluated;
            auto label = candidateName(row) + " / " + (picked ? "chosen" : status);
            if (!row.at("breakdown").is_null()) label += std::format(" / score {:.4g}", row.at("breakdown").at("score").get<double>());
            const auto probability = row.find("probability");
            if (probability != row.end() && probability->is_number())
                label += std::format(" / {:.2f}%", probability->get<double>() * 100.0);
            add(label, DrawColors[static_cast<std::size_t>(color)], Action{ActionKind::DrawAlternative, i});
        };
        const auto i = model.Alternative();
        if (i == NoItem) {
            for (std::size_t j = 0; j < alternatives.size(); ++j) candidateRow(j);
        } else {
            control("All alternatives", ActionKind::DrawAlternative);
            candidateRow(i);
            const auto& candidate = alternatives[i];
            why(candidate.at("reasons"));
            const auto& score = candidate.at("breakdown");
            if (!score.is_null()) add(std::format("Affinity {:.4g}  /  penalty {:.4g}",
                score.at("positiveAffinity").get<double>(), score.at("penalty").get<double>()), Muted);
            for (std::size_t j = 0; j < model.Links().size(); ++j) {
                for (const auto& match : model.Links()[j].matches)
                    if (match.alternative == i) linkRow(j, match.state);
            }
        }
        return;
    }

    std::array<std::size_t, DrawLabels.size()> counts{};
    for (const auto& link : model.Links()) ++counts[static_cast<std::size_t>(link.state)];
    if (counts[1] || counts[2] || counts[3] || (model.ShowUnevaluated() && counts[0]))
        control("Frame connections", ActionKind::DrawFocus);
    control(model.ShowUnevaluated() ? "Hide unevaluated connections" :
        std::format("Show unevaluated connections ({})", counts[0]), ActionKind::DrawUnevaluated);
    add(std::format("{} chosen  /  {} eligible  /  {} blocked", counts[3], counts[2], counts[1]), Muted, {}, true);
    if (!counts[1] && !counts[2] && !counts[3]) add("No scored connections or verified pair blocks for this draw.", Muted);
    for (std::size_t i = 0; i < model.Links().size(); ++i) {
        const auto state = model.Links()[i].state;
        if (state != DrawConnectionState::Unevaluated || model.ShowUnevaluated()) linkRow(i, state);
    }
}

void Renderer::BuildPanel(const SemanticBrowser& browser, int width, const ManualEditor* manual) {
    const auto& view = browser.View();
    const auto& hierarchy = browser.Hierarchy();
    const auto representedBySelection = [&](Vertex vertex) {
        return vertex != view.node && hierarchy.Representative(vertex) == view.node;
    };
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
    if (DrawInspectorOpen(browser)) {
        BuildDrawPanel(width);
        return;
    }
    if (browser.KeywordsVisible()) {
        if (browser.KeywordPending() || browser.KeywordText().empty()) {
            add("Enter keywords to search the catalog", Muted);
            return;
        }
        const auto matches = browser.KeywordMatches();
        if (matches.empty()) {
            add("No catalog matches", Muted);
            return;
        }
        const auto begin = browser.KeywordOffset();
        const auto end = std::min(begin + SemanticBrowser::KeywordPageSize, matches.size());
        section(std::format("Catalog results  /  {}-{} of {}", begin + 1, end, matches.size()));
        if (begin) add("Previous results", Accent, Action{ActionKind::KeywordPage, begin - SemanticBrowser::KeywordPageSize});
        if (end < matches.size()) add("Next results", Accent, Action{ActionKind::KeywordPage, end});
        for (const auto index : matches.subspan(begin, end - begin)) {
            const auto& node = graph_.At(index);
            const auto label = FitLabel(*font_, FieldContext(graph_, index), width - 54, 14);
            add(label, Accent, Action{ActionKind::KeywordResult, index});
            if (!node.source.empty()) {
                const auto trail = FitLabel(*font_, node.id, width - 54, 14);
                add(trail, Muted, Action{ActionKind::KeywordResult, index});
            }
        }
        return;
    }
    if (browser.ToolsVisible() && browser.Tab() != SidebarTab::Calibrate) {
        section("Tools");
        if (manual) {
            add("Authored links", Authored, Action{ActionKind::ManualLibrary});
            add("Link issues", Accent, Action{ActionKind::ManualDiagnostics});
            add("Unclassified branches", Accent, Action{ActionKind::ManualUnclassified});
            add("Catalog revision changes", Accent, Action{ActionKind::ManualRevision});
        }
        if (constraints_) add(browser.RulesVisible() ? "Close rules" : "Configuration rules", Accent, Action{ActionKind::RulePanel});
        if (sceneProjection_) add(browser.SceneVisible() ? "Close scene" : "Scene projection", Accent, Action{ActionKind::SceneProjection});
        if (weighted_) add("Weighted pilot", Accent, Action{ActionKind::WeightedPanel});
    }
    if (browser.Tab() == SidebarTab::Calibrate && connections_ && connections_->Source() != NoItem) {
        if (drawSimulation_) add("Simulate draw", Accent, Action{ActionKind::DrawOpen});
        BuildConnectionsPanel(browser, width);
        return;
    }
    if (browser.Tab() == SidebarTab::Calibrate && weighted_ && browser.SceneVisible()) {
        if (browser.ToolsVisible()) add("Close weighted pilot", Accent, Action{ActionKind::WeightedPanel});
        const auto& result = weighted_->Result();
        const auto& candidates = result.at("candidates");
        const auto text = [](const SceneJson& row, const char* key) { return row.at(key).get<std::string>(); };
        const auto number = [](const SceneJson& row, const char* key) {
            return std::format("{:.4f}", row.at(key).get<double>());
        };
        const auto choice = [&](const SceneJson& value, std::string_view prefix = "") {
            const auto id = value.get<std::string>();
            const auto found = graph_.ids.find(id);
            if (found == graph_.ids.end()) add(std::string(prefix) + id, Ink);
            else add(std::string(prefix) + Title(graph_.At(found->second)), Accent,
                     Action{ActionKind::WeightedVertex, found->second});
        };
        const auto* candidate = weighted_->Candidate();
        const auto* evaluation = weighted_->Evaluation();
        if (candidate || evaluation)
            add("Back to ranking", Accent, Action{ActionKind::WeightedRanking});
        else {
            const auto eligible = result.at("ranking").size();
            section(weighted_->Case().label);
            add(text(result, "status") + "  /  " + std::to_string(eligible) + " eligible of " +
                std::to_string(candidates.size()) + " supplied", Ink);
            for (const auto& id : result.at("ranking")) {
                const auto found = std::ranges::find_if(candidates, [&](const auto& row) { return row.at("id") == id; });
                add(text(*found, "id") + "  /  score " + number(found->at("breakdown"), "score"), Accent,
                    Action{ActionKind::WeightedCandidate, static_cast<std::size_t>(found - candidates.begin())});
            }
            for (std::size_t i = 0; i < candidates.size(); ++i)
                if (candidates[i].at("status") != "eligible")
                    add(text(candidates[i], "id") + "  /  " + text(candidates[i], "status"), Alert,
                        Action{ActionKind::WeightedCandidate, i});
            add("Inspect effective input", Accent, Action{ActionKind::WeightedInput});
            section("Pilot cases");
            for (std::size_t i = 0; i < weighted_->Cases().size(); ++i)
                if (i != weighted_->CaseIndex()) add(weighted_->Cases()[i].label, Accent, Action{ActionKind::WeightedCase, i});
            section("Replay identity");
            add("Revision  /  " + result.at("preferenceRevision").dump(), Muted);
            add("Catalog  /  " + text(result, "catalogRef"), Muted);
            return;
        }
        if (candidate) {
            section(text(*candidate, "id") + "  /  " + text(*candidate, "status"));
            if (const auto& breakdown = candidate->at("breakdown"); !breakdown.is_null()) {
                add("Score " + number(breakdown, "score") + "  /  positive " + number(breakdown, "positiveAffinity") +
                    "  /  penalty " + number(breakdown, "penalty"), Ink);
                section("Effective contributions");
                const auto& contributions = breakdown.at("contributions");
                if (contributions.empty()) add("No effective reviews in this candidate", Muted);
                for (std::size_t i = 0; i < contributions.size(); ++i) {
                    const auto& row = contributions[i];
                    const auto from = EngineVertex(graph_, row.at("from"));
                    const auto to = EngineVertex(graph_, row.at("to"));
                    add(std::format("{:+.4f}  /  {} > {}", row.at("weight").get<double>(),
                        Title(graph_.At(from)), Title(graph_.At(to))), Accent, Action{ActionKind::WeightedContribution, i});
                    if (weighted_->ContributionIndex() != i) continue;
                    add(text(row, "scope") + "  /  " + text(row, "fromOwner") + " > " + text(row, "toOwner"), Ink);
                    if (const auto edge = WeightedGraphEdge(graph_, row))
                        add("Graph relation  /  " + graph_.edges[*edge].type, Ink);
                    else add("No matching directed graph relation", Muted);
                    choice(row.at("from"), "Source  /  ");
                    choice(row.at("to"), "Destination  /  ");
                }
            }
            if (!candidate->at("reasons").empty()) section("Blocking or unresolved reasons");
            for (const auto& reason : candidate->at("reasons"))
                add(text(reason, "owner") + " / " + text(reason, "field") + " / " + text(reason, "code"), Alert);
            if (!candidate->at("diagnostics").empty()) section("Evaluator diagnostics");
            for (const auto& diag : candidate->at("diagnostics"))
                add(text(diag, "owner") + " / " + text(diag, "field") + " / " + text(diag, "code"), Alert);
            section("Requested assignments");
            for (const auto& assignment : candidate->at("assignments")) {
                add(text(assignment, "owner") + " / " + text(assignment, "axis"), Muted);
                if (assignment.at("value").is_null()) add("Unset", Ink);
                else choice(assignment.at("value"));
            }
        }
        if (evaluation) {
            section(candidate ? "Effective candidate selections" : "Effective input selections");
            for (const auto& row : evaluation->at("fields")) {
                if (row.at("canonicalValues").empty() && row.at("state") == "effective") continue;
                add(text(row, "owner") + " / " + text(row, "field") + " / " + text(row, "state") +
                    (row.at("locked") == true ? " [locked]" : ""), Muted);
                for (const auto& value : row.at("canonicalValues")) choice(value);
            }
        }
        return;
    }
    if (browser.Tab() == SidebarTab::Calibrate) {
        if (drawSimulation_) add("Simulate draw", Accent, Action{ActionKind::DrawOpen});
        else if (!weighted_) add("Simulate draw requires an active scene and a weighted-selection SDK.", Muted);
        if (weighted_) add("Open weighted pilot", Accent, Action{ActionKind::WeightedPanel});
        else if (connections_ && view.node != NoItem) add("Use selected node as source", Accent, Action{ActionKind::ConnectionsOpen});
        else add(connections_ ? "Select a source vertex to calibrate connections." :
            "Connection calibration requires a scene draft and a compatible SDK.", Muted);
        return;
    }
    if (browser.Tab() == SidebarTab::Explore && view.node != NoItem) {
        const auto& node = graph_.At(view.node);
        if (node.parent) vertex("Parent  /  " + Title(graph_.At(*node.parent)), *node.parent, Highlight);
        if (!node.children.empty()) {
            section("Source branches");
            for (const auto child : node.children) vertex(Title(graph_.At(child)), child);
        }
        section("Macrodomains");
        for (std::size_t i = 0; i < map_.Macros().size(); ++i)
            add(map_.Macros()[i].label, MacroColor(i), Action{ActionKind::Macro, i});
        return;
    }
    if (sceneProjection_ && browser.Tab() == SidebarTab::Inspect && browser.SceneVisible()) {
        const auto& scene = sceneProjection_->at("effectiveScene");
        const auto& counts = sceneProjection_->at("counts");
        add(counts.at("activeCharacters").dump() + " active / " + counts.at("storedCharacters").dump() +
            " stored / " + counts.at("configuredRelations").dump() + " configured relations", Ink);
        for (const auto& id : scene.at("activeCharacterIds")) {
            const auto key = id.get<std::string>();
            const auto alias = scene.at("characters").at(key).value("alias", std::string{});
            section(alias.empty() ? key : alias + " / " + key);
        }
        for (const auto& row : scene.at("interactions"))
            add(row.at("sourceId").get<std::string>() + " > " + row.at("targetId").get<std::string>() +
                " / " + row.at("typeId").get<std::string>(), Accent);
        section("Canonical selections");
        for (const auto& row : sceneProjection_->at("fields")) {
            const auto label = row.at("owner").get<std::string>() + " / " + row.at("field").get<std::string>() +
                " / " + row.at("state").get<std::string>() + (row.at("locked") == true ? " [locked]" : "");
            add(label, Muted);
            for (const auto& value : row.at("canonicalValues"))
                if (const auto found = graph_.ids.find(value.get<std::string>()); found != graph_.ids.end())
                    vertex(Title(graph_.At(found->second)), found->second);
        }
        if (!sceneProjection_->at("diagnostics").empty()) section("Scene diagnostics");
        for (const auto& diag : sceneProjection_->at("diagnostics"))
            add(diag.at("owner").get<std::string>() + " / " + diag.at("code").get<std::string>(), Alert);
        return;
    }
    if (constraints_ && browser.Tab() == SidebarTab::Inspect && browser.RulesVisible()) {
        const auto count = constraints_->ConflictCount();
        add(std::to_string(count) + " local conflicts", count ? Alert : Ink);
        const auto domains = constraints_->Domains();
        const auto scopeLabel = [&](const ConstraintScope& scope) {
            auto label = Title(graph_.At(scope.axis));
            if (scope.slot != NoConstraintVertex) label = Title(graph_.At(scope.slot)) + "  /  " + label;
            return label;
        };
        const auto showReason = [&](const ConstraintReason& reason) {
            section(RuleRoleName(reason.role));
            add(reason.explanation, Ink);
            if (reason.declaration != NoConstraintVertex)
                add(SourceLocation(graph_.At(reason.declaration)), Accent, Action{ActionKind::RuleSource, reason.declaration});
            for (const auto value : reason.values)
                add(FieldContext(graph_, value) + "  /  " + graph_.At(value).id, Muted,
                    Action{ActionKind::RuleSource, value});
        };
        if (search_) add(search_->Visible() ? "Back to draft" : "Explore configurations", Accent,
                         Action{ActionKind::SearchPanel});
        if (search_ && search_->Visible()) {
            const auto current = browser.RuleScope();
            if (current < domains.size() && constraints_->Kind(current) != ConstraintKind::Action) {
                if (!search_->Includes(current))
                    add("Include " + scopeLabel(domains[current].scope), Accent, Action{ActionKind::SearchScope, current});
            }
            for (const auto scope : search_->Scopes())
                add("Remove scope  /  " + scopeLabel(domains[scope].scope), Accent, Action{ActionKind::SearchScope, scope});
            const auto locks = DraftLocks(*constraints_);
            add(std::to_string(locks.size()) + (search_->EffectiveOnly() ? " required effective values" : " locked draft values"),
                Accent, Action{ActionKind::SearchEffective});
            const auto* report = search_->Report();
            if (!report || report->stop != SearchStop::Running) {
                add("Find a configuration", Accent, Action{ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Find)});
                add("Enumerate up to 24", Accent, Action{ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Enumerate)});
                add("Sample up to 24", Accent, Action{ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Sample)});
                add("Change sample seed  /  " + std::to_string(search_->Seed()), Muted, Action{ActionKind::SearchSeed});
                add("Count configurations", Accent, Action{ActionKind::SearchRun, static_cast<std::size_t>(SearchMode::Count)});
            } else add("Cancel search", Alert, Action{ActionKind::SearchCancel});
            if (!search_->Error().empty()) add(search_->Error(), Alert);
            if (!report) return;
            if (search_->DraftRevision() != constraints_->Revision()) add("Result uses an earlier draft", Alert);
            section(std::string(SearchStatusName(report->status)) + "  /  " + std::string(SearchStopName(report->stop)));
            add(std::string(report->countExact ? "Exact" : "Lower bounds") + "  /  effective " + report->effectiveCount +
                "  /  raw " + report->rawCount, Ink);
            if (report->independentCardinality) add("Independent cardinality  /  " + *report->independentCardinality, Ink);
            add(std::to_string(report->states) + " states  /  " + std::to_string(report->pruned) + " pruned  /  " +
                std::to_string(report->unresolved) + " unresolved", Muted);
            if (!report->witnesses.empty()) {
                const auto shown = search_->Witness();
                section("Witness " + std::to_string(shown + 1) + " of " + std::to_string(report->witnesses.size()));
                if (shown > 0) add("Previous witness", Accent, Action{ActionKind::SearchWitness, shown - 1});
                if (shown + 1 < report->witnesses.size())
                    add("Next witness", Accent, Action{ActionKind::SearchWitness, shown + 1});
                for (const auto& row : report->witnesses[shown].raw) {
                    const auto use = row.use == ValueUse::Effective ? "Effective" :
                                     row.use == ValueUse::Hidden ? "Hidden" : "Inapplicable";
                    vertex(scopeLabel(row.choice.scope) + "  /  " + Title(graph_.At(row.choice.value)) + "  /  " + use +
                           (row.locked ? "  /  locked" : ""), row.choice.value);
                }
            }
            if (report->firstConflict) showReason(*report->firstConflict);
            return;
        }
        if (browser.RuleScope() >= domains.size()) {
            const auto relevant = [&](const ConstraintDomain& domain) {
                return domain.scope.axis == view.node || domain.scope.slot == view.node ||
                    std::ranges::find(domain.options, view.node, &EvaluatedOption::value) != domain.options.end() ||
                    std::ranges::any_of(domain.options, [](const auto& option) { return option.selected; });
            };
            for (const auto pinned : {true, false}) {
                section(pinned ? "CURRENT VERTEX AND SELECTED SCOPES" : "DIMENSION SCOPES");
                for (std::size_t i = 0; i < domains.size(); ++i)
                    if (relevant(domains[i]) == pinned) add(scopeLabel(domains[i].scope), Accent, Action{ActionKind::RuleScope, i});
            }
            return;
        }
        const auto& domain = domains[browser.RuleScope()];
        add("Choose a scope", Accent, Action{ActionKind::RuleScopes});
        section(scopeLabel(domain.scope));
        add(graph_.At(domain.scope.axis).id, Muted);
        if (domain.scope.slot != NoConstraintVertex) add(graph_.At(domain.scope.slot).id, Muted);
        if (domain.context) showReason(*domain.context);
        if (domain.suggestion) showReason(*domain.suggestion);
        const auto inspected = std::ranges::find(domain.options, view.node, &EvaluatedOption::value);
        if (inspected != domain.options.end() && inspected->reason) showReason(*inspected->reason);
        const auto kind = constraints_->Kind(browser.RuleScope());
        if (kind == ConstraintKind::Mode || kind == ConstraintKind::Piece || kind == ConstraintKind::Property) {
            const auto profiles = constraints_->Profiles();
            const auto slot = kind == ConstraintKind::Property ? domain.scope.slot : domain.scope.axis;
            for (const auto& garment : profiles.garments) {
                if (kind != ConstraintKind::Mode && garment.slot != slot) continue;
                add(Title(graph_.At(garment.slot)) + "  /  " + Title(graph_.At(garment.piece)) +
                    "  /  " + graph_.At(garment.declaration).value, Muted);
                add("Profile declaration", Accent, Action{ActionKind::RuleSource, garment.declaration});
            }
            if (kind == ConstraintKind::Mode && profiles.legacy)
                add("Legacy profile", Accent,
                    Action{ActionKind::RuleSource, *profiles.legacy});
        }
        section("DRAFT OPTIONS");
        for (const auto& option : domain.options) {
            add(std::string(option.selected ? "Remove  /  " : "Add  /  ") + Title(graph_.At(option.value)) + "  /  " +
                std::string(OptionStateName(option.state)), RuleColor(option.state, option.selected),
                Action{ActionKind::RuleToggle, option.value});
        }
        return;
    }
    const auto filter = manual ? manual->Filter() : LinkFilter::Both;
    const auto includeImported = [&](std::size_t index) {
        return !manual || Includes(map_, manual->Query(), Imported(graph_.edges[index]));
    };
    const bool showImported = filter != LinkFilter::Authored;
    const bool showAuthored = manual && AllowsOrigin(filter, RelationOrigin::Authored);
    const bool inspectingImported = view.relation != NoItem && includeImported(view.relation);
    const auto includeAuthored = [&](const ManualLink& link, const LinkEndpoints& pair) {
        const auto& query = manual->Query();
        if (!pair.from || !pair.to) {
            return query.region == NoItem && query.contentClass.empty() && query.type.empty() &&
                query.direction == DirectionFilter::Any && query.intensity == IntensityFilter::Any;
        }
        return Includes(map_, query, {*pair.from, *pair.to, RelationName(link.fields.kind), RelationOrigin::Authored,
            link.fields.direction == LinkDirection::Directed, link.fields.intensity});
    };

    if (manual) {
        const auto& overlay = manual->Overlay();
        const auto command = [&](std::string label, ActionKind action, pxColorRgba color = Authored) {
            add(label, color, Action{action});
        };
        const auto authoredRow = [&](std::size_t i, bool diagnostic = false) {
            const auto& link = overlay.Links()[i];
            const auto pair = overlay.Resolve(link.fields);
            const auto type = RelationName(link.fields.kind);
            const auto resolved = pair.from && pair.to;
            const auto contradicted = overlay.Contradicted(i);
            if (diagnostic ? resolved && !contradicted : !includeAuthored(link, pair)) return;
            const auto from = pair.from ? FieldContext(graph_, *pair.from) : std::string("unresolved origin");
            const auto to = pair.to ? FieldContext(graph_, *pair.to) : std::string("unresolved destination");
            const auto arrow = link.fields.direction == LinkDirection::Directed ? " > " : " - ";
            const auto issue = !resolved ? "Unresolved  /  " : contradicted ? "Conflict  /  " : "";
            add(issue + std::string(type) + "  /  " + link.fields.title + "  /  " + from + arrow + to,
                diagnostic ? Alert : RelationColor(type), Action{ActionKind::ManualInspect, i});
        };
        if (manual->Filters()) {
            const auto& query = manual->Query();
            const auto select = [&](std::string label, ActionKind kind, std::size_t index, bool active) {
                add((active ? "[x] " : "     ") + label, active ? Highlight : Accent, Action{kind, index});
            };
            section("RELATION PROVENANCE");
            const std::array origins{"All relations", "Imported (explicit and derived)", "Authored", "Explicit", "Derived"};
            for (std::size_t i = 0; i < origins.size(); ++i)
                select(origins[i], ActionKind::ManualOriginFilter, i, i == static_cast<std::size_t>(query.origin));
            section("DIRECTION");
            const std::array directions{"Any direction", "Directed", "Undirected"};
            for (std::size_t i = 0; i < directions.size(); ++i)
                select(directions[i], ActionKind::ManualDirectionFilter, i, i == static_cast<std::size_t>(query.direction));
            section("INTENSITY");
            const std::array intensities{"Any intensity", "Unscored", "Below 0.5", "0.5 through 1"};
            for (std::size_t i = 0; i < intensities.size(); ++i)
                select(intensities[i], ActionKind::ManualIntensityFilter, i, i == static_cast<std::size_t>(query.intensity));
            section("DOMAIN OF EITHER ENDPOINT");
            select("All domains", ActionKind::ManualDomainFilter, NoItem, query.region == NoItem);
            for (std::size_t i = 0; i < map_.Macros().size(); ++i)
                select(map_.Macros()[i].label, ActionKind::ManualDomainFilter, i, query.region == i);
            section("CONTENT CLASS OF EITHER ENDPOINT");
            select("All content", ActionKind::ManualClassFilter, NoItem, query.contentClass.empty());
            for (std::size_t i = 0; i < map_.ContentClasses().size(); ++i)
                select(map_.ContentClasses()[i], ActionKind::ManualClassFilter, i, query.contentClass == map_.ContentClasses()[i]);
            section("RELATION TYPE");
            select("All types", ActionKind::ManualTypeFilter, NoItem, query.type.empty());
            for (std::size_t i = 0; i < manual->Types().size(); ++i)
                select(manual->Types()[i], ActionKind::ManualTypeFilter, i, query.type == manual->Types()[i]);
            return;
        }
        if (manual->Unclassified()) {
            section("UNCLASSIFIED SOURCE STRUCTURE  /  " + std::to_string(map_.UnclassifiedCount()) + " vertices");
            if (map_.MissingMappings()) add(std::to_string(map_.MissingMappings()) + " configuration IDs are absent", Alert);
            for (const auto vertexId : map_.UnclassifiedRoots()) vertex(FieldContext(graph_, vertexId), vertexId);
            return;
        }
        if (manual->RevisionView()) {
            const auto& changes = map_.Changes();
            section("CATALOG REVISION");
            add(changes.previousDigest.empty() ? "Initial load" : "Previous SHA-256  /  " + changes.previousDigest, Muted);
            const auto show = [&](std::string label, const std::vector<std::string>& ids) {
                section(label + "  /  " + std::to_string(ids.size()));
                for (const auto& id : ids) {
                    const auto match = graph_.ids.find(id);
                    if (match != graph_.ids.end()) vertex(FieldContext(graph_, match->second) + "  /  " + id, match->second);
                    else add(id, Alert);
                }
            };
            show("ADDED", changes.added);
            show("MODIFIED", changes.modified);
            show("REMOVED", changes.removed);
            show("REINSERTED", changes.reinserted);
            return;
        }
        if (manual->Diagnostics()) {
            section("CONTRADICTED  /  " + std::to_string(overlay.ContradictedCount()));
            section("UNRESOLVED  /  " + std::to_string(overlay.UnresolvedCount()));
            for (std::size_t i = 0; i < overlay.Links().size(); ++i) authoredRow(i, true);
            return;
        }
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
            add("Intensity (0 through 1, blank = unscored): " + manual->IntensityText(),
                manual->Field() == TextField::Intensity ? Highlight : Authored, Action{ActionKind::ManualIntensity});
            section("RELATION TYPE");
            for (std::size_t i = 0; i < static_cast<std::size_t>(RelationKind::Count); ++i) {
                const auto kind = static_cast<RelationKind>(i);
                const auto type = RelationName(kind);
                add(std::string(type) + (draft->kind == kind ? "  [selected]" : ""), RelationColor(type),
                    Action{ActionKind::ManualKind, i});
            }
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
            command("Clear relation selection", ActionKind::DismissRelation, Accent);
            const auto type = RelationName(link->fields.kind);
            section("AUTHORED / " + std::string(type));
            add(RuleRoleName(RuleRole::Association), Muted);
            add(link->fields.title, RelationColor(type), {}, true);
            add("Intensity: " + (link->fields.intensity ? Weight(*link->fields.intensity) : std::string("unscored")), Ink);
            const auto index = static_cast<std::size_t>(link - overlay.Links().data());
            if (overlay.Contradicted(index)) add("A contradictory assertion exists on these endpoints", Alert);
            const auto endpoints = overlay.Resolve(link->fields);
            const bool directed = link->fields.direction == LinkDirection::Directed;
            add("Direction  /  " + std::string(InspectionDirection(hierarchy, view.node, endpoints.from.value_or(NoItem),
                endpoints.to.value_or(NoItem), directed)), Ink);
            const auto endpoint = [&](const std::string& id, std::optional<Vertex> index, bool from) {
                const std::string name = directed ? (from ? "From" : "To") : (from ? "Endpoint A" : "Endpoint B");
                if (index) {
                    command(name + " / " + FieldContext(graph_, *index) + (hierarchy.Visible(*index) ? "" : " [folded]"),
                            from ? ActionKind::ManualFrom : ActionKind::ManualTo);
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
            for (std::size_t i = 0; i < overlay.Links().size(); ++i) authoredRow(i);
            section("OVERLAY FILE");
            add(PathLabel(overlay.Path()), Muted);
            return;
        } else if (view.node != NoItem && overlay.Writable()) {
            command("Add manual link", ActionKind::ManualNew);
        }
    }

    const SemanticMacro* macro = view.macro == NoItem ? nullptr : &map_.Macros().at(view.macro);
    if (view.node == NoItem) {
        if (browser.Tab() == SidebarTab::Inspect) {
            add("Select a node to inspect its relations.", Muted);
            return;
        }
        if (!macro) {
            if (clusterLayout_ && clusterLayout_->HasPresentOverrides())
                add("Reset all catalog clusters", Accent, Action{ActionKind::ResetClusters});
            section("MACRODOMAINS");
            for (std::size_t i = 0; i < map_.Macros().size(); ++i) {
                const auto& region = map_.Macros()[i];
                add(region.label, MacroColor(i), Action{ActionKind::Macro, i});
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
    if (clusterLayout_ && clusterLayout_->HasOverride(view.node))
        add("Reset cluster to automatic", Accent, Action{ActionKind::ResetCluster, view.node});
    const auto* anchor = map_.Anchor(view.node);
    const auto relationLabel = [](const Edge& edge) {
        return std::string(OriginName(Imported(edge).origin)) + "  /  " + edge.type;
    };
    const auto relationRow = [&](std::size_t index) {
        const auto& edge = graph_.edges[index];
        const bool incoming = edge.to == view.node && edge.from != view.node;
        const auto other = incoming ? edge.from : edge.to;
        add(relationLabel(edge) + (edge.directed ? (incoming ? "  <  " : "  >  ") : "  -  ") + FieldContext(graph_, other), RelationColor(edge.type),
            Action{ActionKind::Relation, index});
    };

    if (inspectingImported) {
        const auto& edge = graph_.edges.at(view.relation);
        const auto& from = graph_.At(edge.from);
        const auto& to = graph_.At(edge.to);
        add("Clear relation selection", Accent, Action{ActionKind::DismissRelation});
        section(edge.derivation ? "DERIVED RELATION" : "EXPLICIT RELATION");
        add(edge.type, RelationColor(edge.type), {}, true);
        add("Direction  /  " + std::string(InspectionDirection(hierarchy, view.node, edge.from, edge.to, edge.directed)), Ink);
        add(graph_.RelationRole(edge.type), Muted);
        add(std::string(edge.directed ? "From  /  " : "Endpoint A  /  ") + FieldContext(graph_, edge.from) +
            (hierarchy.Visible(edge.from) ? "" : " [folded]"),
            Accent, Action{ActionKind::FollowFrom, view.relation});
        add(from.id, Ink);
        add(SourceLocation(from), Muted);
        add(std::string(edge.directed ? "To  /  " : "Endpoint B  /  ") + FieldContext(graph_, edge.to) +
            (hierarchy.Visible(edge.to) ? "" : " [folded]"),
            RelationColor(edge.type), Action{ActionKind::FollowTo, view.relation});
        add(to.id, Ink);
        add(SourceLocation(to), Muted);
        add("Qualifier  " + (edge.qualifier.empty() ? std::string("(empty)") : edge.qualifier), Highlight);
        add("Layout weight  " + Weight(edge.weight), Muted);
        section("PROVENANCE");
        if (edge.derivation) {
            add("Rule  /  " + edge.derivation->rule, Muted);
            if (const auto& observation = edge.derivation->coOccurrence) {
                add("Distinct prefabs  /  " + std::to_string(observation->frequency), Highlight);
                add("Recorded together when the prefab is selected and both fields are unlocked.", Muted);
                for (const auto& context : observation->contexts) {
                    vertex("Endpoint A axis  /  " + Title(graph_.At(context.fromAxis)), context.fromAxis);
                    vertex("Endpoint B axis  /  " + Title(graph_.At(context.toAxis)), context.toAxis);
                    if (context.requiredTheme) {
                        vertex("Required theme  /  " + Title(graph_.At(*context.requiredTheme)), *context.requiredTheme);
                    }
                    for (const auto prefab : context.prefabs) {
                        const auto& node = graph_.At(prefab);
                        vertex("Prefab  /  " + Title(node) + "  /  " + node.sourceId, prefab);
                    }
                }
            }
            if (edge.derivation->scope) {
                const auto scope = *edge.derivation->scope;
                vertex("Scope  /  " + Title(graph_.At(scope)), scope);
                add(graph_.At(scope).id, Ink);
            }
            for (const auto declaration : edge.derivation->declarations) {
                vertex("Declaration  /  " + SourceLocation(graph_.At(declaration)), declaration);
            }
        } else add(SourceLocation(from), Ink);
        if (edge.type == "prefab-default") add("Declared prefab default", Muted);
        if (edge.type == "template-condition") add("Lexical marker [cat:  /  branch truth unevaluated", Muted);
    } else {
        struct IncidentRow { std::string label; std::string_view type; Action action; };
        std::vector<IncidentRow> incoming, outgoing, undirected;
        const auto append = [&](Vertex from, Vertex to, bool directed, std::string_view type,
                                RelationOrigin origin, Action action, std::string_view title = {}) {
            const auto row = [&](std::vector<IncidentRow>& list, std::string_view arrow, Vertex other) {
                auto label = std::string(OriginName(origin)) + "  /  " + std::string(type) + "  " +
                    std::string(arrow) + "  " + (other == NoItem ? "Unresolved endpoint" : FieldContext(graph_, other));
                if (other != NoItem && !hierarchy.Visible(other)) label += " [folded]";
                if (!title.empty()) label += "  /  " + std::string(title);
                list.push_back({std::move(label), type, action});
            };
            if (!directed) row(undirected, "-", from == view.node ? to : from);
            else {
                if (to == view.node) row(incoming, "<-", from);
                if (from == view.node) row(outgoing, "->", to);
            }
        };
        for (const auto index : selected.relations) {
            if (!includeImported(index)) continue;
            const auto edge = Imported(graph_.edges[index]);
            append(edge.from, edge.to, edge.directed, edge.type, edge.origin, {ActionKind::Relation, index});
        }
        if (showAuthored) {
            const auto& overlay = manual->Overlay();
            for (const auto index : overlay.Incident(view.node)) {
                const auto& link = overlay.Links()[index];
                const auto pair = overlay.Resolve(link.fields);
                if (!includeAuthored(link, pair)) continue;
                const auto title = overlay.Contradicted(index) ? link.fields.title + " [conflict]" : link.fields.title;
                append(pair.from.value_or(NoItem), pair.to.value_or(NoItem), link.fields.direction == LinkDirection::Directed,
                    RelationName(link.fields.kind), RelationOrigin::Authored, {ActionKind::ManualInspect, index}, title);
            }
        }
        add("Incoming " + std::to_string(incoming.size()) + "  /  Outgoing " + std::to_string(outgoing.size()) +
            "  /  Undirected " + std::to_string(undirected.size()), Ink);
        const auto group = [&](std::string_view name, const std::vector<IncidentRow>& list) {
            if (list.empty()) return;
            section(name);
            for (const auto& row : list) add(row.label, RelationColor(row.type), row.action);
        };
        group("INCOMING", incoming);
        group("OUTGOING", outgoing);
        group("UNDIRECTED", undirected);
    }

    if (hierarchy.Collapsed(view.node)) {
        add(std::to_string(hierarchy.HiddenDescendants(view.node)) + " folded descendants", Highlight);
    }
    if (showAuthored && hierarchy.Collapsed(view.node) && !inspectingImported) {
        const auto& overlay = manual->Overlay();
        const auto heading = rows_.size();
        section("AUTHORED RELATIONS INSIDE FOLD");
        for (std::size_t i = 0; i < overlay.Links().size(); ++i) {
            const auto& link = overlay.Links()[i];
            const auto pair = overlay.Resolve(link.fields);
            if (pair.from == view.node || pair.to == view.node || !includeAuthored(link, pair)) continue;
            if ((!pair.from || !representedBySelection(*pair.from)) && (!pair.to || !representedBySelection(*pair.to))) continue;
            const auto endpoint = [&](std::optional<Vertex> vertex) {
                return vertex ? FieldContext(graph_, *vertex) : std::string("Unresolved endpoint");
            };
            const auto type = RelationName(link.fields.kind);
            const auto connector = link.fields.direction == LinkDirection::Directed ? "  ->  " : "  -  ";
            const auto issue = !pair.from || !pair.to ? "Unresolved  /  " : overlay.Contradicted(i) ? "Conflict  /  " : "";
            add(issue + std::string(type) + "  /  " + endpoint(pair.from) + connector + endpoint(pair.to) + "  /  " + link.fields.title,
                RelationColor(type), Action{ActionKind::ManualInspect, i});
        }
        if (rows_.size() == heading + 1) rows_.resize(heading);
    }

    if (anchor) {
        if (map_.IsSharedDomain(anchor->domain)) {
            section("SHARED DOMAIN");
            if (anchor->domain == view.node) add(Title(graph_.At(anchor->domain)) + "  /  canonical domain", Accent);
            else vertex(Title(graph_.At(anchor->domain)) + "  /  canonical reference", anchor->domain);
            add(graph_.At(anchor->domain).id, Ink);
        }
        section("OPTIONS  /  " + std::to_string(anchor->options.size()));
        for (const auto option : anchor->options) vertex(Title(graph_.At(option)), option);
    }
    if (showImported && !inspectingImported) {
        if (hierarchy.Collapsed(view.node)) {
            const auto heading = rows_.size();
            section("IMPORTED RELATIONS INSIDE FOLD");
            for (std::size_t i = 0; i < graph_.edges.size(); ++i) {
                const auto& edge = graph_.edges[i];
                if (edge.type == "contains" || edge.from == view.node || edge.to == view.node) continue;
                if ((representedBySelection(edge.from) || representedBySelection(edge.to)) && includeImported(i)) {
                    add(relationLabel(edge) + "  /  " + FieldContext(graph_, edge.from) +
                        (edge.directed ? "  >  " : "  -  ") + FieldContext(graph_, edge.to),
                        RelationColor(edge.type), Action{ActionKind::Relation, i});
                }
            }
            if (rows_.size() == heading + 1) rows_.resize(heading);
        }
    }
    if (!browser.SourceDetailsVisible()) return;
    section("GRAPH ID");
    add(selected.id, Ink);
    if (!selected.source.empty()) {
        section("JSON ORIGIN");
        add(SourceLocation(selected), Ink);
    }
    if (map_.RegionAt(view.node) == NoItem) add("Unclassified source vertex", Muted);
    for (const auto& tag : map_.Tags(view.node)) add("Content class  /  " + tag, Muted);
    if (selected.type != "array" && selected.type != "object" && selected.type != "root") {
        section("SOURCE VALUE  /  " + selected.type);
        add(selected.value.empty() ? "\"\"" : selected.value, Ink);
    }
    section("ORIGINAL STRUCTURE");
    if (selected.parent) vertex("Parent  /  " + Title(graph_.At(*selected.parent)), *selected.parent, Highlight);
    for (const auto child : selected.children) vertex(Title(graph_.At(child)), child);
    if (!showImported || hierarchy.Collapsed(view.node)) return;
    bool childHeading = false;
    for (const auto child : selected.children) {
        for (const auto index : graph_.At(child).relations) {
            if (graph_.edges[index].from != child || !includeImported(index)) continue;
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
        if (hit.Contains(point)) return hit.action;
    }
    return std::nullopt;
}

std::optional<Vertex> Renderer::ClusterHandle(pxPoint point) const {
    for (const auto& hit : std::views::reverse(hits_))
        if (hit.Contains(point)) return hit.clusterHandle ? std::optional(hit.action.index) : std::nullopt;
    return std::nullopt;
}

std::optional<pxPoint> Renderer::ClusterHandlePoint(Vertex source) const {
    for (const auto& hit : hits_) {
        if (!hit.clusterHandle || hit.action.index != source) continue;
        const pxPoint point{hit.x + hit.width * 0.5, hit.y + hit.height * 0.5};
        if (ClusterHandle(point) == source) return point;
    }
    return std::nullopt;
}

bool Renderer::BeginClusterDrag(pxPoint point) {
    if (const auto handle = ClusterHandle(point)) {
        clusterDrag_ = ClusterDrag{*handle, point};
        return true;
    }
    return false;
}

void Renderer::ClusterChanged(Vertex source) {
    if (std::ranges::find(editedClusters_, source) == editedClusters_.end()) editedClusters_.push_back(source);
}

void Renderer::DragCluster(pxPoint point, bool depth, const Navigation& navigation) {
    auto& drag = *clusterDrag_;
    const auto delta = point - drag.last;
    if (!drag.moved && glm::dot(delta, delta) < 16.0) return;
    drag.moved = true;
    drag.last = point;
    const auto& volume = Place(drag.source).volume;
    auto anchor = volume.Center();
    anchor.y = volume.high.y;
    if (clusterLayout_->Translate(drag.source, navigation.DragOffset(anchor, delta, depth)))
        ClusterChanged(drag.source);
}

std::optional<Vertex> Renderer::EndClusterDrag(bool cancel) {
    const auto drag = clusterDrag_;
    clusterDrag_.reset();
    if (drag && drag->moved) clusterLayout_->Save();
    return drag && !drag->moved && !cancel ? std::optional(drag->source) : std::nullopt;
}

void Renderer::ScaleCluster(Vertex source, double notches) {
    if (!std::isfinite(notches) || notches == 0.0) return;
    if (clusterLayout_->ScaleBy(source, std::exp(std::clamp(notches, -100.0, 100.0) * 0.12))) {
        ClusterChanged(source);
        clusterLayout_->Save();
    }
}

void Renderer::ResetCluster(Vertex source) {
    if (clusterLayout_ && clusterLayout_->Reset(source)) {
        ClusterChanged(source);
        clusterLayout_->Save();
    }
}

void Renderer::ResetClusters() {
    if (!clusterLayout_) return;
    for (const auto source : clusterLayout_->ResetPresent()) ClusterChanged(source);
    clusterLayout_->Save();
}

std::optional<pxPoint> Renderer::ControlPoint(Action action) const {
    for (const auto& hit : std::views::reverse(hits_)) {
        if (hit.action == action) return pxPoint{hit.x + hit.width / 2, hit.y + hit.height / 2};
    }
    return std::nullopt;
}

std::optional<pxPoint> Renderer::ConnectionWeightPoint(double fraction) const {
    if (!connectionWeightSlider_) return std::nullopt;
    const auto& slider = *connectionWeightSlider_;
    return pxPoint{std::lerp(slider.left, slider.right, fraction), slider.y};
}

bool Renderer::BeginConnectionWeightDrag(pxPoint point) {
    if (!connectionWeightSlider_ || !connections_->CanPreview() || connections_->ReloadRequired()) return false;
    const auto& slider = *connectionWeightSlider_;
    if (point.x < slider.left - 7 || point.x > slider.right + 7 || std::abs(point.y - slider.y) > 10) return false;
    connectionWeightDrag_ = slider;
    DragConnectionWeight(point);
    return true;
}

void Renderer::DragConnectionWeight(pxPoint point) {
    if (!connectionWeightDrag_) return;
    const auto& slider = *connectionWeightDrag_;
    connections_->SetSliderWeight((point.x - slider.left) / (slider.right - slider.left));
}

void Renderer::DrawConnectionWeightSlider(int left, int panel, int y) {
    const WeightSlider slider{left + 48.0, left + panel - 48.0, y + 10.0};
    if (!connections_->ReloadRequired()) connectionWeightSlider_ = slider;
    const auto middle = std::midpoint(slider.left, slider.right);
    Rect(slider.left, slider.y - 1, slider.right - slider.left, 3, {70, 88, 112});
    for (const auto x : {slider.left, middle, slider.right}) Rect(x - 0.5, slider.y - 5, 1, 11, Muted);
    Label("-1", slider.left - 25, y + 2, 12, Ink);
    Label("0", middle - 3, y + 15, 11, Ink);
    Label("+1", slider.right + 10, y + 2, 12, Ink);
    if (const auto weight = connections_->ProposedWeight()) {
        const auto x = std::lerp(slider.left, slider.right, (*weight + 1.0) * 0.5);
        Rect(x - 4, slider.y - 6, 8, 13, {248, 176, 74});
    }
}

void Renderer::DrawPanel(const SemanticBrowser& browser, pixie::FramebufferSize size, const ManualEditor* manual) {
    connectionWeightSlider_.reset();
    const auto& view = browser.View();
    const bool calibrating = browser.Tab() == SidebarTab::Calibrate;
    const bool inspecting = browser.Tab() == SidebarTab::Inspect;
    const bool weightedVisible = weighted_ && calibrating && browser.SceneVisible();
    const bool drawVisible = DrawInspectorOpen(browser);
    const bool connectionsVisible = !DrawInspectorActive(browser) && calibrating && connections_ && connections_->Source() != NoItem;
    const bool showFilters = manual && inspecting && view.node != NoItem && !browser.KeywordsVisible() && !browser.RulesVisible();
    const int panelTop = showFilters ? 251 : 211;
    constexpr int rowHeight = 22;
    const auto panel = PanelWidth(size.width);
    const auto left = size.width - panel;
    Rect(left, 0, panel, size.height, {18, 26, 39});
    Rect(left, 0, 1, size.height, {48, 63, 82});
    const bool destinations = connectionsVisible && browser.DestinationSearch();
    const bool searchEditing = destinations ? connections_->Field() == ConnectionField::Search : browser.KeywordEditing();
    const auto query = destinations ? connections_->Search() : browser.KeywordText();
    const auto fieldWidth = panel - 32 - (connectionsVisible ? 112 : 0);
    const bool existing = ConnectionWeightEditingAvailable && destinations && connections_->Relations();
    const auto searchContext = existing ? "Connections" : "Destinations";
    const auto searchPlaceholder = destinations ? (existing ? "Search connections" : "Search destinations") : "Search catalog";
    const auto searchText = query.empty() && !searchEditing ? std::string(searchPlaceholder) : query + (searchEditing ? "|" : "");
    Button(FitLabel(*font_, searchText, fieldWidth - 70, 14), left + 16, 14, fieldWidth,
           {ActionKind::KeywordSearch}, true, searchEditing);
    Label("Ctrl+F", left + 16 + fieldWidth - 47, 18, 13, Muted);
    if (connectionsVisible)
        Button(destinations ? searchContext : "Catalog", left + 22 + fieldWidth, 14, 106, {ActionKind::KeywordScope});
    const auto tabWidth = (panel - 44) / 3;
    const std::array tabs{"Explore", "Inspect", "Calibrate"};
    for (std::size_t i = 0; i < tabs.size(); ++i)
        Button(tabs[i], left + 16 + (tabWidth + 6) * i, 54, tabWidth, {ActionKind::SidebarTab, i}, true,
               static_cast<std::size_t>(browser.Tab()) == i);
    const bool manualPage = manual && (manual->Filters() || manual->Library() || manual->Diagnostics() ||
        manual->Unclassified() || manual->RevisionView());
    const bool sourceDetailsControl = inspecting && view.node != NoItem && !browser.KeywordsVisible() &&
        !manualPage && (!manual || (!manual->Inspected() && !manual->Draft())) && !browser.RulesVisible() &&
        !(sceneProjection_ && browser.SceneVisible());
    const bool back = drawVisible || browser.CanGoBack() || browser.ToolsVisible() || browser.KeywordsVisible() ||
        (connectionsVisible && connections_->Link()) || (inspecting && (manualPage || browser.RulesVisible()));
    Button("Back", left + 16, 94, 54, {ActionKind::Back}, back);
    Button("Overview", left + 76, 94, 77, {ActionKind::Overview});
    Button("Source tree", left + 159, 94, 87, {ActionKind::Raw});
    const bool hasTools = !drawVisible && (calibrating ? connectionsVisible || weighted_ : manual || constraints_ || sceneProjection_ || weighted_);
    Button("Tools", left + panel - 74, 94, 58, {ActionKind::SidebarTools}, hasTools, browser.ToolsVisible());
    const auto nodeValid = view.node != NoItem;
    const auto* macro = view.macro == NoItem ? nullptr : &map_.Macros().at(view.macro);
    const auto title = browser.KeywordsVisible() ? std::string("Catalog search") :
        drawVisible ? std::string("Draw inspector") :
        connectionsVisible ? std::string(ConnectionWeightEditingAvailable ? "Calibrate connections" : "Connection review") :
        weightedVisible ? std::string("Weighted pilot") :
        calibrating ? std::string("Calibration") :
        inspecting && sceneProjection_ && browser.SceneVisible() ? std::string("Experimental scene") :
        inspecting && browser.RulesVisible() && constraints_ ?
        (search_ && search_->Visible() ? std::string("Configuration search") : std::string("Partial configuration")) :
        inspecting && manual && manual->Inspected() ? std::string("Authored relation") :
        inspecting && manual && manual->Library() ? std::string("Authored links") :
        nodeValid ? Title(graph_.At(view.node)) : macro ? macro->label : "Semantic explorer";
    const auto accent = macro ? MacroColor(view.macro) : Accent;
    const auto subtitleWidth = panel - 46 - (sourceDetailsControl ? 137 : 0);
    Label(FitLabel(*font_, title, panel - 46, 24), left + 22, 135, 24, Ink);
    if (browser.KeywordsVisible()) {
        Label("Names and canonical IDs", left + 23, 172, 14, Muted);
    } else if (drawVisible) {
        Label("One field varies in the active scene", left + 23, 172, 14, Muted);
    } else if (connectionsVisible) {
        const auto source = "Source  /  " + Title(graph_.At(connections_->Source()));
        Label(FitLabel(*font_, source, panel - 46, 14), left + 23, 172, 14, accent);
    } else if (weightedVisible) {
        Label(FitLabel(*font_, weighted_->Case().label, panel - 46, 14), left + 23, 172, 14, accent);
    } else if (nodeValid && view.axis != NoItem && view.axis != view.node) {
        const auto& axis = graph_.At(view.axis);
        const auto text = "Axis  /  " + Title(axis);
        Label(FitLabel(*font_, text, subtitleWidth, 14), left + 23, 172, 14, accent);
        hits_.push_back({static_cast<double>(left + 22), 168, static_cast<double>(subtitleWidth), 22, {ActionKind::Select, view.axis}});
    } else if (nodeValid && macro && view.group != NoItem) {
        Label(FitLabel(*font_, macro->label + "  /  " + macro->groups[view.group].label, subtitleWidth, 14),
              left + 23, 172, 14, accent);
    } else if (macro) {
        Label("Choose a subdomain", left + 23, 172, 14, accent);
    } else if (nodeValid && !calibrating && !inspecting) {
        Label(FitLabel(*font_, SourceLocation(graph_.At(view.node)), panel - 46, 14), left + 23, 172, 14, accent);
    }
    if (sourceDetailsControl)
        Button(browser.SourceDetailsVisible() ? "Hide source details" : "Show source details",
               left + panel - 158, 163, 142, {ActionKind::SourceDetails}, true, browser.SourceDetailsVisible());
    if (showFilters) {
        const auto filter = manual->Filter();
        Button("All", left + 16, 201, 47, {ActionKind::ManualBoth}, true, filter == LinkFilter::Both);
        Button("Imported", left + 69, 201, 83, {ActionKind::ManualImported}, true, filter == LinkFilter::Imported);
        Button("Authored", left + 158, 201, 83, {ActionKind::ManualAuthored}, true, filter == LinkFilter::Authored);
        Button(manual->Filters() ? "Done" : "Filters", left + panel - 78, 201, 62, {ActionKind::ManualFilters}, true,
               manual->Filters());
    }
    Rect(left + 21, panelTop - 14, panel - 42, 1, {48, 63, 82});
    const auto visible = std::max(1, (size.height - panelTop - 13) / rowHeight);
    scrollLimit_ = std::max(0, static_cast<int>(rows_.size()) - visible);
    const auto scroll = std::min(browser.Scroll(), scrollLimit_);
    for (auto row = scroll; row < std::min(scroll + visible, static_cast<int>(rows_.size())); ++row) {
        const auto y = panelTop + (row - scroll) * rowHeight;
        const auto& info = rows_[row];
        if (info.slider) {
            DrawConnectionWeightSlider(left, panel, y);
            continue;
        }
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

std::optional<Vertex> Renderer::FollowTarget(const SemanticBrowser& browser) const {
    if (!highlighted_) return std::nullopt;
    const auto& link = *highlighted_;
    const auto& hierarchy = browser.Hierarchy();
    const auto selected = browser.View().node;
    const bool atDestination = selected == link.to ||
        (selected == hierarchy.Representative(link.to) && selected != hierarchy.Representative(link.from));
    return atDestination ? link.from : link.to;
}

const AnchorRouting* Renderer::Anchors() const { return geometry_->Anchors(); }
std::span<const BundleCorridor> Renderer::BundleCorridors(EdgeLayer layer) const {
    return layer == EdgeLayer::Incident ? incidentBundles_.Corridors() : geometry_->Bundles().Corridors();
}

void Renderer::DrawBundleEvidence(const pixie::View& view, std::size_t corridor, EdgeLayer layer) const {
    const bool incident = layer == EdgeLayer::Incident;
    auto draw = (incident ? incidentBundles_ : geometry_->Bundles()).Draws();
    if (corridor >= draw.corridors.size()) throw std::out_of_range("No such bundle corridor");
    draw.corridors = draw.corridors.subspan(corridor, 1);
    const EdgeBuffer empty;
    if (incident) edges_.Draw(view, {}, empty, empty, {}, nullptr, {}, draw);
    else edges_.Draw(view, {}, empty, empty, {}, nullptr, draw);
}

void Renderer::DrawNodeMarkers(const pixie::View& view) const {
    geometry_->DrawMarkers(view, nodeSelection_.Current());
}

void Renderer::DrawMapLabels(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size) {
    const auto& view = browser.View();
    const auto& hierarchy = browser.Hierarchy();
    const auto viewport = navigation.Camera().Viewport();
    const auto project = [&](pxVec3 point) -> std::optional<pxPoint> {
        const auto position = navigation.Camera().WorldToScreen(point);
        if (position && position->pixel.x > 6 && position->pixel.x < viewport.width - 6 &&
            position->pixel.y > GraphHeaderHeight + 9 &&
            position->pixel.y < size.height - GraphFooterHeight - 14) return position->pixel;
        return std::nullopt;
    };
    const auto& sources = graph_.At(graph_.root).children;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (!hierarchy.Visible(sources[i])) continue;
        const auto& volume = Place(sources[i]).volume;
        auto anchor = volume.Center();
        anchor.y = volume.high.y;
        const auto pixel = project(anchor);
        if (!pixel || pixel->y < GraphHeaderHeight + 22) continue;
        const auto maxWidth = viewport.width - pixel->x - 14;
        if (maxWidth < 38) continue;
        auto title = graph_.At(sources[i]).label;
        if (!title.empty() && title.front() >= 'a' && title.front() <= 'z') title.front() -= 'a' - 'A';
        constexpr int labelSize = 17;
        const auto label = FitLabel(*font_, title, maxWidth, labelSize);
        const auto x = pixel->x + 9, y = pixel->y - 22;
        const auto width = font_->Measure(label, labelSize).x + 10;
        Rect(x - 5, y - 2, width, 23, {12, 21, 33, 238});
        Label(label, x, y, labelSize, SourceLabelColor(i));
        hits_.push_back({x - 5, y - 2, width, 23, {ActionKind::Select, sources[i]}, clusterLayout_ != nullptr});
    }

    std::vector<pxPoint> visiblePoles;
    if (const auto* anchors = Anchors()) {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            for (const auto& anchor : anchors->Points().subspan(i * AnchorPoleCount, AnchorPoleCount)) {
                const bool inspected = inspectedAnchors_ &&
                    (anchor.ref == inspectedAnchors_->exit || anchor.ref == inspectedAnchors_->entry);
                const bool used = view.node == NoItem ? overviewEdgesVisible_ && anchor.connections != 0 :
                    std::ranges::find(incidentAnchors_, anchor.ref) != incidentAnchors_.end();
                if (!inspected && (highlighted_ || !used)) continue;
                const auto pixel = project(anchor.position);
                // Name backgrounds are drawn over these shapes. Keep an
                // exposed pole visible even when its rim meets a label.
                if (!pixel || std::ranges::any_of(hits_, [&](const Hit& hit) { return hit.Contains(*pixel); }))
                    continue;
                auto color = SourceLabelColor(i);
                color.a = inspected ? 255 : 192;
                const float radius = inspected ? 3.5f : 2.5f;
                pixie::ShapeInstance dot;
                dot.position = {static_cast<float>(pixel->x), static_cast<float>(pixel->y)};
                dot.scale = {radius, radius};
                dot.color = color;
                shapes_.Submit(pixie::ShapeKind::Circle, dot);
                if (inspected) Ring(*pixel, 7.0f, color);
                if (regions_ && volumeOutlinesVisible_) visiblePoles.push_back(*pixel);
            }
        }
    }
    if (regions_ && volumeOutlinesVisible_) DrawRegionLabels(navigation, browser, visiblePoles);

    if (constraints_ && browser.RulesVisible()) {
        const auto domains = constraints_->Domains();
        const auto focus = browser.RuleScope();
        std::map<Vertex, std::pair<OptionState, bool>> marks;
        // A shared option is drawn once. The inspected scope takes precedence
        // over results for other consumers of the same canonical vertex.
        for (const auto& entry : constraints_->Changes()) {
            if (entry.state != OptionState::Available && domains[entry.domain].scope.slot == NoConstraintVertex)
                marks.try_emplace(entry.value, entry.state, false);
        }
        if (focus < domains.size()) for (const auto& option : domains[focus].options)
            marks.insert_or_assign(option.value, std::pair{option.state, option.selected});
        for (const auto& [vertex, state] : marks) {
            if (hierarchy.Visible(vertex)) {
                if (const auto pixel = project(Place(vertex).position)) Ring(*pixel, 7, RuleColor(state.first, state.second));
            }
        }
    }
    if (highlighted_) {
        const auto& edge = *highlighted_;
        const auto color = RelationColor(edge.type);
        for (const auto endpoint : {edge.from, edge.to}) {
            if (const auto point = project(Place(hierarchy.Representative(endpoint)).position)) {
                Ring(*point, 10, color);
            }
        }
        const auto label = FitLabel(*font_, std::string(InspectionDirection(hierarchy, view.node, edge.from, edge.to, edge.directed)) +
            "  /  " + std::string(OriginName(edge.origin)) + "  /  " + std::string(edge.type), viewport.width - 65, 16);
        Rect(19, size.height - 96, font_->Measure(label, 16).x + 28, 31, {30, 38, 51});
        Label(label, 33, size.height - 92, 16, color);
    }
}

void Renderer::DrawRegionLabels(const Navigation& navigation, const SemanticBrowser& browser,
                                std::span<const pxPoint> poles) {
    const auto candidates = regions_->Labels();
    if (candidates.empty()) return;
    struct Bounds {
        double left, top, right, bottom;
        double Gap(const Bounds& other) const {
            return std::max({other.left - right, left - other.right, other.top - bottom, top - other.bottom});
        }
    };
    std::vector<Bounds> occupied;
    occupied.reserve(hits_.size() + poles.size() + 20);
    for (const auto& hit : hits_) occupied.push_back({hit.x, hit.y, hit.x + hit.width, hit.y + hit.height});
    for (const auto& pole : poles) occupied.push_back({pole.x - 8, pole.y - 8, pole.x + 8, pole.y + 8});

    const auto& camera = navigation.Camera();
    const auto size = camera.Viewport();
    const auto reserveMarker = [&](Vertex vertex) {
        if (const auto marker = camera.WorldToScreen(Place(vertex).position)) {
            const auto [x, y] = marker->pixel;
            occupied.push_back({x - 13, y - 13, x + 13, y + 13});
        }
    };
    const auto selected = browser.View().node;
    if (selected != NoItem) {
        reserveMarker(selected);
        occupied.push_back({16, GraphHeaderHeight + 6, 282, GraphHeaderHeight + 36});
    }
    if (highlighted_) {
        reserveMarker(browser.Hierarchy().Representative(highlighted_->from));
        reserveMarker(browser.Hierarchy().Representative(highlighted_->to));
        occupied.push_back({16, size.height - 98.0, 490, size.height - 64.0});
    }

    constexpr int FontSize = 14, BadgeHeight = 21;
    constexpr double Gutter = 5.0;
    const auto colors = regions_->MarkerColors();
    std::array<int, 4> drawn{};
    for (const auto& region : candidates) {
        const auto& node = graph_.At(region.vertex);
        if (drawn[node.depth] >= (node.depth == 2 ? 10 : 8) || region.opacity < 0.30f) continue;
        const auto title = FitLabel(*font_, RegionTitle(graph_, region.vertex), 150, FontSize);
        if (title.empty()) continue;
        const auto width = font_->Measure(title, FontSize).x + 18;
        const auto x = region.center.x - width * 0.5;
        const auto offset = std::clamp(region.radius * 0.32, 12.0, 43.0);
        double bestGap = Gutter;
        Bounds best{};
        for (const auto y : {region.center.y - offset - BadgeHeight, region.center.y + offset,
                             region.center.y - BadgeHeight * 0.5}) {
            const Bounds box{x, y, x + width, y + BadgeHeight};
            auto gap = std::min({box.left - 8, size.width - 8 - box.right, box.top - GraphHeaderHeight,
                                 size.height - GraphFooterHeight - box.bottom});
            for (const auto& other : occupied) gap = std::min(gap, box.Gap(other));
            if (gap <= bestGap) continue;
            bestGap = gap;
            best = box;
            if (gap >= 14.0) break;
        }
        if (bestGap <= Gutter) continue;
        const auto opacity = region.opacity * std::clamp((bestGap - Gutter) / 9.0, 0.0, 1.0);
        if (opacity < 0.28) continue;
        const auto channel = [](double value) { return static_cast<unsigned char>(std::clamp(value, 0.0, 255.0)); };
        const auto tint = glm::mix(colors[region.vertex], pxVec3f(0.91f, 0.94f, 0.98f), 0.45f);
        const pxColorRgba ink{channel(255 * tint.r), channel(255 * tint.g), channel(255 * tint.b), channel(255 * opacity)};
        Rect(best.left, best.top, width, BadgeHeight, {15, 24, 37, channel(232 * opacity)});
        Rect(best.left + 4, best.top + 5, 2, BadgeHeight - 10, ink);
        Label(title, best.left + 10, best.top + 1, FontSize, ink);
        occupied.push_back(best);
        ++drawn[node.depth];
    }
}

void Renderer::ApplyWeightedAction(Action action) {
    if (!weighted_) return;
    switch (action.kind) {
    case ActionKind::WeightedCase: weighted_->ChooseCase(action.index); break;
    case ActionKind::WeightedRanking: weighted_->ChooseCase(weighted_->CaseIndex()); break;
    case ActionKind::WeightedInput: weighted_->ChooseCandidate(std::nullopt); break;
    case ActionKind::WeightedCandidate: weighted_->ChooseCandidate(action.index); break;
    case ActionKind::WeightedContribution: weighted_->ChooseContribution(action.index); break;
    default: break;
    }
}

void Renderer::UpdateOverlay(std::optional<VisibleRelation> highlight, const SceneHierarchy& hierarchy,
                             std::optional<double> weight) {
    const auto endpoints = highlight ? std::optional(std::pair{hierarchy.Representative(highlight->from),
        hierarchy.Representative(highlight->to)}) : std::nullopt;
    std::optional<AnchorRoute> route;
    if (endpoints && highlight->type != "contains") {
        if (const auto* anchors = Anchors()) route = anchors->Resolve(endpoints->first, endpoints->second);
    }
    if (highlight == highlighted_ && weight == highlightedWeight_ && endpoints == highlightEndpoints_ &&
        route == inspectedAnchors_ && editedClusters_.empty()) return;
    highlightEndpoints_ = endpoints;
    inspectedAnchors_ = route;
    highlighted_ = std::move(highlight);
    highlightedWeight_ = weight;
    if (!route) relationBundle_.Upload({}, {});
    if (!highlighted_) {
        relationEdges_.Reset();
        return;
    }
    const auto& link = *highlighted_;
    const auto from = Place(endpoints->first).position;
    const auto to = Place(endpoints->second).position;
    auto style = RelationEdgeStyle(link, EdgeLayer::Highlight);
    if (weight) style = WeightedEdgeStyle(style, *weight);
    std::vector<EdgeSegment> segments;
    auto approach = from;
    if (route) {
        const auto& anchors = *Anchors();
        const auto exit = anchors.Point(route->exit).position;
        const auto entry = anchors.Point(route->entry).position;
        const BundleStrand strand{{pxVec3f(from), pxVec3f(to), style}, pxVec3f(0.0f)};
        relationBundle_.Upload(std::span(&strand, 1), {{pxVec3f(exit), pxVec3f(entry), 0.0f, 0, 1}});
        approach = entry;
    } else if (connected_) {
        if (from == to) approach = AddEdgeLoop(segments, from, Place(endpoints->first).radius, style);
        else segments.push_back({pxVec3f(from), pxVec3f(to), style});
    } else {
        auto apex = (from + to) * 0.5 + pxVec3(0, 4.2, 8.5);
        if (from == to) {
            const auto left = apex + pxVec3(3, 0, 0);
            apex.x -= 3;
            segments.push_back({pxVec3f(from), pxVec3f(left), style});
            segments.push_back({pxVec3f(left), pxVec3f(apex), style});
        } else segments.push_back({pxVec3f(from), pxVec3f(apex), style});
        segments.push_back({pxVec3f(apex), pxVec3f(to), style});
        approach = apex;
    }
    if (link.directed) {
        AddEdgeArrow(segments, approach, to, Place(endpoints->second).radius, style);
    }
    relationEdges_.Upload(segments);
}

void Renderer::UpdateIncident(Vertex selected, const ManualEditor* manual, const SceneHierarchy& hierarchy) {
    const auto relations = IncidentRelations(graph_, map_, manual ? &manual->Overlay() : nullptr, selected,
                                             manual ? manual->Query() : RelationQuery{});
    incidentRelationCount_ = relations.size();
    incidentAnchors_ = geometry_->BuildIncident(selected, relations, hierarchy, incidentEdges_, incidentBundles_);
}

std::optional<Box> Renderer::DrawBounds(const SceneHierarchy& hierarchy, Vertex endpoint) const {
    if (endpoint != NoItem) return Place(hierarchy.Representative(endpoint)).volume;
    if (!drawSimulation_) return {};
    std::optional<Box> bounds;
    for (const auto& link : drawSimulation_->Links()) {
        if (link.state == DrawConnectionState::Unevaluated && !drawSimulation_->ShowUnevaluated()) continue;
        for (const auto vertex : {link.from, link.to}) {
            const auto& placement = Place(hierarchy.Representative(vertex));
            const auto padding = pxVec3(std::max(placement.radius, 1.5));
            const auto low = placement.position - padding;
            const auto high = placement.position + padding;
            if (bounds) *bounds = {glm::min(bounds->low, low), glm::max(bounds->high, high)};
            else bounds = Box{low, high};
        }
    }
    return bounds;
}

void Renderer::UpdateDrawOverlay(const SceneHierarchy& hierarchy) {
    std::vector<EdgeSegment> segments;
    std::set<std::tuple<Vertex, Vertex, bool, DrawConnectionState>> drawn;
    // Shared projected endpoints use separate lanes for different states.
    for (const auto& link : drawSimulation_->Links() | std::views::reverse) {
        const bool unevaluated = link.state == DrawConnectionState::Unevaluated;
        if (unevaluated && !drawSimulation_->ShowUnevaluated()) continue;
        auto from = hierarchy.Representative(link.from);
        auto to = hierarchy.Representative(link.to);
        const bool directed = !link.importedEdge || graph_.edges[*link.importedEdge].directed;
        if (!directed && from > to) std::swap(from, to);
        if (!drawn.emplace(from, to, directed, link.state).second) continue;
        const auto& start = Place(from);
        const auto& end = Place(to);
        const auto index = static_cast<std::size_t>(link.state);
        EdgeStyle style{{ToMeshColor(DrawColors[index]), unevaluated ? 1.0f : 2.5f},
                        {unevaluated ? 0.55f : 1.0f, unevaluated ? 0.0f : 0.28f, 0.0f, 0.0f}};
        if (from == to) {
            const auto approach = AddEdgeLoop(segments, start.position, start.radius + index * 0.45, style);
            if (directed) AddEdgeArrow(segments, approach, end.position, end.radius, style);
        } else {
            const auto delta = end.position - start.position;
            const auto lane = std::min(7.0, glm::length(delta) * 0.15) * (0.30 * index - 0.35);
            const auto bend = (start.position + end.position) * 0.5 + pxVec3(0, lane, lane);
            segments.push_back({pxVec3f(start.position), pxVec3f(bend), style});
            segments.push_back({pxVec3f(bend), pxVec3f(end.position), style});
            if (directed) AddEdgeArrow(segments, bend, end.position, end.radius, style);
        }
    }
    if (segments.empty()) drawEdges_.Reset();
    else drawEdges_.Upload(segments);
}

void Renderer::Draw(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size,
                    const ManualEditor* manual) {
    const auto beforePrepare = TraceClock::now();
    if (trace_) trace_->ResetFrame();
    const auto viewport = navigation.Camera().Viewport();
    const auto panel = PanelWidth(size.width);
    const auto& view = browser.View();
    const auto& hierarchy = browser.Hierarchy();
    if (drawSimulation_) drawSimulation_->SyncPreferences();
    const bool drawVisible = DrawInspectorOpen(browser);
    const auto drawRevision = drawVisible ? drawSimulation_->Revision() : NoItem;
    const auto drawOverlay = drawVisible && drawSimulation_->HasResult() ? drawSimulation_->OverlayRevision() : NoItem;
    if (nodeSelection_.Update(graph_, view.node, manual)) geometry_->UpdateMarkerSelection(nodeSelection_.Roles());
    const auto revision = manual ? manual->Revision() : NoItem;
    const bool rulesVisible = browser.Tab() == SidebarTab::Inspect && constraints_ && browser.RulesVisible();
    const auto ruleRevision = rulesVisible ? constraints_->Revision() : NoItem;
    const bool rulesChanged = rulesVisible != previousRulesVisible_ || ruleRevision != previousRuleRevision_ ||
        (rulesVisible && browser.RuleScope() != previousRuleScope_);
    const auto searchRevision = rulesVisible && search_ ? search_->Revision() : NoItem;
    const auto weightedRevision = weighted_ && browser.SceneVisible() ? weighted_->Revision() : NoItem;
    const auto weightedChanged = weightedRevision != previousWeightedRevision_;
    const bool connectionContext = connections_ && connections_->Source() != NoItem &&
        (browser.Tab() == SidebarTab::Calibrate || connections_->Source() == view.node);
    const auto connectionRevision = connectionContext ? connections_->Revision() : NoItem;
    const auto connectionsChanged = connectionRevision != previousConnectionRevision_;
    const auto sceneVisible = (sceneProjection_ || weighted_) && browser.SceneVisible();
    const auto sceneChanged = hierarchy.Revision() != previousHierarchyRevision_;
    const auto sidebarChanged = browser.SidebarRevision() != previousSidebarRevision_;
    const auto relationInputsChanged = !previousView_ || manual != previousManual_ || revision != previousManualRevision_;
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty()) {
        geometry_->Update(hierarchy, manual, relationInputsChanged, editedClusters_);
        previousHierarchyRevision_ = hierarchy.Revision();
    }
    if (regions_) {
        if (sceneChanged || !editedClusters_.empty()) regions_->Invalidate();
        if (volumeOutlinesVisible_) regions_->Update(navigation, hierarchy, layout_);
    }
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty() || rulesChanged || view != previousView_ || panel != previousWidth_ ||
        sceneVisible != previousSceneVisible_ || weightedChanged || connectionsChanged ||
        searchRevision != previousSearchRevision_ || sidebarChanged || drawRevision != previousDrawRevision_) {
        BuildPanel(browser, panel, manual);
        previousRuleRevision_ = ruleRevision;
        previousRulesVisible_ = rulesVisible;
        previousRuleScope_ = browser.RuleScope();
        previousSearchRevision_ = searchRevision;
        previousSceneVisible_ = sceneVisible;
        previousWidth_ = panel;
        previousConnectionRevision_ = connectionRevision;
        previousSidebarRevision_ = browser.SidebarRevision();
        previousDrawRevision_ = drawRevision;
    }
    if (drawOverlay != previousDrawOverlayRevision_ || (drawOverlay != NoItem && (sceneChanged || !editedClusters_.empty()))) {
        if (drawOverlay == NoItem) drawEdges_.Reset();
        else UpdateDrawOverlay(hierarchy);
        previousDrawOverlayRevision_ = drawOverlay;
    }
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty() || view != previousView_ ||
        weightedChanged || connectionsChanged || sidebarChanged) {
        if (!previousView_ || !editedClusters_.empty() || view.node != previousView_->node) {
            selectionVolume_.Destroy();
            selectionOutline_.Reset();
            if (view.node != NoItem && !graph_.At(view.node).children.empty()) {
                const auto& place = Place(view.node);
                if (place.cluster.radius > 0.0) {
                    std::vector<EdgeSegment> segments;
                    Outline(segments, place.cluster, {0.86f, 0.58f, 0.22f}, 1.0f);
                    selectionOutline_.Upload(segments);
                } else {
                    pixie::Mesh3D box;
                    Outline(box, place.volume, 0.047);
                    if (!selectionVolume_.Create(box)) throw std::runtime_error("Cannot upload the selected vertex volume");
                }
            }
        }
        std::optional<VisibleRelation> highlight;
        std::optional<double> weight;
        const bool showPreference = connectionContext && (browser.Tab() == SidebarTab::Calibrate ||
            (view.relation == NoItem && (!manual || !manual->Inspected())));
        if (const auto* link = showPreference ? connections_->Highlight() : nullptr) {
            const auto from = graph_.ids.find(link->at("from").get_ref<const std::string&>());
            const auto to = graph_.ids.find(link->at("to").get_ref<const std::string&>());
            if (from != graph_.ids.end() && to != graph_.ids.end()) {
                const auto provenance = link->at("origin") == "override" &&
                    !(ConnectionWeightEditingAvailable && connections_->CanSave()) ?
                    RelationOrigin::PreferenceOverride : RelationOrigin::PreferencePreview;
                highlight = VisibleRelation{from->second, to->second, "preference", provenance, true, std::nullopt};
                if (!link->at("weight").is_null()) weight = link->at("weight").get<double>();
            }
        } else if (const auto* contribution = weightedRevision != NoItem ? weighted_->Contribution() : nullptr) {
            if (const auto edge = WeightedGraphEdge(graph_, *contribution)) {
                highlight = Imported(graph_.edges[*edge]);
                weight = contribution->at("weight").get<double>();
            }
        } else if (const auto* link = manual ? manual->Inspected() : nullptr) {
            const auto ends = manual->Overlay().Resolve(link->fields);
            if (ends.from && ends.to) {
                const auto type = RelationName(link->fields.kind);
                const auto directed = link->fields.direction == LinkDirection::Directed;
                const VisibleRelation relation{*ends.from, *ends.to, type, RelationOrigin::Authored, directed, link->fields.intensity};
                if (Includes(map_, manual->Query(), relation)) highlight = relation;
            }
        } else if (view.relation != NoItem && (!manual || manual->Filter() != LinkFilter::Authored)) {
            const auto& edge = graph_.edges.at(view.relation);
            if (!manual || Includes(map_, manual->Query(), Imported(edge)))
                highlight = Imported(edge);
        }
        UpdateOverlay(std::move(highlight), hierarchy, weight);
        if (sceneChanged || relationInputsChanged || !editedClusters_.empty() || !previousView_ ||
            view.node != previousView_->node)
            UpdateIncident(view.node, manual, hierarchy);
        previousView_ = view;
        previousManual_ = manual;
        previousManualRevision_ = revision;
        previousWeightedRevision_ = weightedRevision;
    }
    editedClusters_.clear();
    const auto before3d = TraceClock::now();
    if (trace_) trace_->prepareMs = TraceElapsed(beforePrepare);
    hits_.clear();
    glViewport(0, 0, viewport.width, viewport.height);
    glClearColor(0.029f, 0.045f, 0.070f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    const auto camera = navigation.Camera().MakeView();
    const auto drawBatches = [&](std::span<const pixie::MeshDraw3D> batches) {
        while (!batches.empty()) {
            const auto batch = batches.first(std::min<std::size_t>(batches.size(), 128));
            if (!meshRenderer_.Draw(camera, batch))
                throw std::runtime_error("Pixie rejected the graph mesh pass");
            batches = batches.subspan(batch.size());
        }
    };
    if (volumeOutlinesVisible_) {
        drawBatches(geometry_->VolumeDraws());
        if (selectionVolume_.IsValid()) {
            const auto draw = DrawMesh(selectionVolume_, {0.86f, 0.58f, 0.22f});
            drawBatches(std::span(&draw, 1));
        }
    }
    DrawNodeMarkers(camera);
    outlineDraws_.clear();
    if (volumeOutlinesVisible_) {
        if (regions_ && !regions_->Contours().Empty()) outlineDraws_.push_back(&regions_->Contours());
        const auto folds = geometry_->OutlineDraws();
        outlineDraws_.insert(outlineDraws_.end(), folds.begin(), folds.end());
    }
    const auto* selectedOutline = volumeOutlinesVisible_ ? &selectionOutline_ : nullptr;
    if (drawOverlay != NoItem) {
        edges_.Draw(camera, {}, relationEdges_, drawEdges_, outlineDraws_, selectedOutline);
    } else {
        const bool showOverviewEdges = overviewEdgesVisible_ && view.node == NoItem;
        edges_.Draw(camera, showOverviewEdges ? geometry_->EdgeDraws() : std::span<const EdgeBuffer* const>{},
                    incidentEdges_, relationEdges_, outlineDraws_, selectedOutline,
                    showOverviewEdges ? geometry_->Bundles().Draws() : EdgeBundles::DrawBuffer{}, incidentBundles_.Draws(),
                    relationBundle_.Draws(), highlighted_ && highlighted_->directed);
    }

    const auto beforeUi = TraceClock::now();
    if (trace_) trace_->submit3dMs = TraceElapsed(before3d);
    glViewport(0, 0, size.width, size.height);
    glDisable(GL_DEPTH_TEST);
    const pixie::View screen(pxMat4(1.0),
        glm::ortho(0.0, static_cast<double>(size.width), static_cast<double>(size.height), 0.0, -1.0, 1.0), size);
    DrawMapLabels(navigation, browser, size);
    Rect(0, 0, viewport.width, GraphHeaderHeight, {14, 22, 34});
    Rect(0, GraphHeaderHeight - 1, viewport.width, 1, {44, 57, 75});
    Label("Catgirls Calibrator", 22, 20, 29, Ink);
    Label(std::to_string(graph_.nodes.size()) + " nodes  /  " + std::to_string(graph_.edges.size()) +
           " graph edges  /  " + std::to_string(graph_.dimensions.size()) + " dimensions", 24, 65, 15, Muted);
    if (manual) {
        const auto count = manual->Overlay().Writable() ? std::to_string(manual->Overlay().Links().size()) : "?";
        Label(std::to_string(derivedCount_) + " derived  /  " + count + " authored" +
              (manual->Overlay().Pending() ? "  /  pending save" : ""), 24, 85, 14, Authored);
    }
    if (view.node != NoItem || view.macro != NoItem) {
        Button("Focus  F", viewport.width - 107, 31, 87, {ActionKind::Focus});
    }
    if (viewport.width >= 475) {
        const int right = view.node != NoItem || view.macro != NoItem ? 116 : 20;
        Button(drawVisible ? "Close draw" : "Simulate draw", viewport.width - right - 127, 31, 127,
               {ActionKind::DrawOpen}, drawSimulation_ != nullptr, drawVisible);
    }
    const bool branchSelected = view.node != NoItem && !graph_.At(view.node).children.empty();
    if (branchSelected) {
        const auto label = hierarchy.Collapsed(view.node) ? "Expand branch  X" : "Collapse branch  X";
        Button(label, 20, GraphHeaderHeight + 8, 141, {ActionKind::ToggleBranch, view.node});
    }
    if (const auto target = FollowTarget(browser)) {
        Button("Follow link  T", branchSelected ? 167 : 20, GraphHeaderHeight + 8, 111, {ActionKind::FollowScene, *target});
    }
    Rect(0, size.height - GraphFooterHeight, viewport.width, GraphFooterHeight, {14, 22, 34});
    constexpr int hintLeft = 16;
    const auto hintWidth = viewport.width - 2 * hintLeft;
    for (const std::string_view hint : {
            "Right drag Look  /  Alt+right drag Orbit  /  Middle drag Pan  /  Wheel Zoom  /  W/S Up/down  /  F Focus  /  Home  /  F1 Volumes  /  F2 Overview edges",
            "R drag Look  /  Alt+R Orbit  /  M drag Pan  /  Wheel Zoom  /  F Focus  /  F1 Volumes  /  F2 Overview edges",
            "R drag Look  /  Alt+R Orbit  /  Wheel Zoom  /  F2 Overview edges",
            "F1 Volumes  /  F2 Overview edges"}) {
        if (font_->Measure(hint, 14).x > hintWidth) continue;
        Label(hint, hintLeft, size.height - 42, 14, Muted);
        break;
    }
    const auto lensHint = std::format("FOV {:.1f}°   Ctrl+wheel   /   Ctrl+0 reset", navigation.VerticalFov());
    const auto compactLensHint = std::format("FOV {:.1f}°  Ctrl+wheel / Ctrl+0", navigation.VerticalFov());
    const bool fullLensHint = font_->Measure(lensHint, 14).x <= hintWidth;
    const auto& caption = fullLensHint ? lensHint : compactLensHint;
    const int lensSize = font_->Measure(caption, 14).x <= hintWidth ? 14 : 12;
    Label(caption, hintLeft, size.height - 23, lensSize, Accent);
    if (clusterLayout_) {
        const auto notice = clusterLayout_->Notice();
        const std::string_view hint = notice.empty() ? "Cluster name  Drag / Shift+drag depth / Alt+wheel spacing" : notice;
        const auto right = hintLeft + font_->Measure(caption, lensSize).x + 24;
        if (right + font_->Measure(hint, 14).x <= viewport.width - hintLeft) {
            Label(hint, right, size.height - 23, 14, notice.empty() ? Muted : Highlight);
        } else if (!notice.empty()) {
            Label(FitLabel(*font_, notice, hintWidth, 14), hintLeft, size.height - 42, 14, Highlight);
        }
    }
    DrawPanel(browser, size, manual);
    shapes_.Flush(screen);
    sprites_.Flush(screen);
    if (trace_) trace_->submitUiMs = TraceElapsed(beforeUi);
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
