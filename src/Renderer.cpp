#include "Renderer.hpp"
#include "SceneGeometry.hpp"
#include "ClusterLayout.hpp"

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
#include <map>
#include <ranges>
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
    geometry_ = std::make_unique<SceneGeometry>(graph_, map_, layout_, trace_);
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

void Renderer::Button(std::string_view label, double x, double y, double width, Action action, bool enabled) {
    Rect(x, y, width, 29, enabled ? pxColorRgba{31, 47, 65} : pxColorRgba{20, 29, 42});
    Label(label, x + 10, y + 4, 14, enabled ? Ink : Muted);
    if (enabled) hits_.push_back({x, y, width, 29, action});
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
    if (sceneProjection_ && browser.SceneVisible()) {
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
    if (constraints_ && browser.RulesVisible()) {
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
            if (diagnostic ? resolved && !contradicted :
                !resolved ? manual->Query().region != NoItem || !manual->Query().contentClass.empty() ||
                            !manual->Query().type.empty() || manual->Query().direction != DirectionFilter::Any ||
                            manual->Query().intensity != IntensityFilter::Any :
                !Includes(map_, manual->Query(), {*pair.from, *pair.to, type, RelationOrigin::Authored,
                   link.fields.direction == LinkDirection::Directed, link.fields.intensity})) return;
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
            section("NEIGHBORHOOD DEPTH  /  " + std::to_string(query.depth));
            select("Fewer hops", ActionKind::ManualDepth, 0, false);
            select("More hops", ActionKind::ManualDepth, 1, false);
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
            const auto type = RelationName(link->fields.kind);
            section("AUTHORED / " + std::string(type));
            add(RuleRoleName(RuleRole::Association), Muted);
            add(link->fields.title, RelationColor(type), {}, true);
            add("Intensity: " + (link->fields.intensity ? Weight(*link->fields.intensity) : std::string("unscored")), Ink);
            const auto index = static_cast<std::size_t>(link - overlay.Links().data());
            if (overlay.Contradicted(index)) add("A contradictory assertion exists on these endpoints", Alert);
            add("Direction: " + std::string(DirectionName(link->fields.direction)), Ink);
            const auto endpoints = overlay.Resolve(link->fields);
            const auto endpoint = [&](const std::string& id, std::optional<Vertex> index, bool from) {
                const auto name = from ? std::string("From") : std::string("To");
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
            command("New link from selected vertex", ActionKind::ManualNew);
        }
        if (showAuthored && view.node != NoItem) {
            const auto authored = overlay.Incident(view.node);
            if (!authored.empty()) {
                const auto heading = rows_.size();
                section("AUTHORED RELATIONS");
                const auto before = rows_.size();
                for (const auto index : authored) authoredRow(index);
                if (rows_.size() == before) rows_.resize(heading);
            }
            if (hierarchy.Collapsed(view.node)) {
                const auto heading = rows_.size();
                section("AUTHORED RELATIONS INSIDE FOLD");
                for (std::size_t i = 0; i < overlay.Links().size(); ++i) {
                    const auto pair = overlay.Resolve(overlay.Links()[i].fields);
                    if (pair.from == view.node || pair.to == view.node) continue;
                    if ((pair.from && representedBySelection(*pair.from)) ||
                        (pair.to && representedBySelection(*pair.to))) authoredRow(i);
                }
                if (rows_.size() == heading + 1) rows_.resize(heading);
            }
        }
    }

    const SemanticMacro* macro = view.macro == NoItem ? nullptr : &map_.Macros().at(view.macro);
    if (view.node == NoItem) {
        if (!macro) {
            if (clusterLayout_ && clusterLayout_->HasPresentOverrides())
                add("Reset all catalog clusters", Accent, Action{ActionKind::ResetClusters});
            section("MACRODOMAINS");
            for (std::size_t i = 0; i < map_.Macros().size(); ++i) {
                const auto& region = map_.Macros()[i];
                add(region.label, MacroColor(i), Action{ActionKind::Macro, i});
            }
            section("SOURCE STRUCTURE");
            if (manual) {
                add("Catalog revision changes", Accent, Action{ActionKind::ManualRevision});
                add("Unclassified source branches", Accent, Action{ActionKind::ManualUnclassified});
            }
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

    section("GRAPH ID");
    add(selected.id, Ink);
    if (hierarchy.Collapsed(view.node)) {
        add(std::to_string(hierarchy.HiddenDescendants(view.node)) + " folded descendants", Highlight);
    }
    if (!selected.source.empty()) {
        section("JSON ORIGIN");
        add(SourceLocation(selected), Ink);
    }
    if (showImported && view.relation != NoItem && includeImported(view.relation)) {
        const auto& edge = graph_.edges.at(view.relation);
        const auto& from = graph_.At(edge.from);
        const auto& to = graph_.At(edge.to);
        section(edge.derivation ? "DERIVED RELATION" : "EXPLICIT RELATION");
        add(edge.type, RelationColor(edge.type), {}, true);
        add(graph_.RelationRole(edge.type), Muted);
        add(std::string(edge.directed ? "From  /  " : "Endpoint A  /  ") + FieldContext(graph_, edge.from) +
            (hierarchy.Visible(edge.from) ? "" : " [folded]"),
            Accent, Action{ActionKind::FollowFrom, view.relation});
        add(from.id, Ink);
        add(std::string(edge.directed ? "To  /  " : "Endpoint B  /  ") + Title(to) +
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
    if (showImported && view.relation == NoItem) {
        const auto count = std::ranges::count_if(selected.relations, includeImported);
        if (count) section("IMPORTED RELATIONS  /  " + std::to_string(count));
        for (const auto index : selected.relations) if (includeImported(index)) relationRow(index);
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

void Renderer::DrawPanel(const SemanticBrowser& browser, pixie::FramebufferSize size, const ManualEditor* manual) {
    const int panelTop = manual ? 230 : 151;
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
    const auto title = sceneProjection_ && browser.SceneVisible() ? std::string("Experimental scene") :
        browser.RulesVisible() && constraints_ ?
        (search_ && search_->Visible() ? std::string("Configuration search") : std::string("Partial configuration")) :
        manual && manual->Inspected() ? std::string("Authored relation") :
        manual && manual->Library() ? std::string("Authored links") :
        nodeValid ? Title(graph_.At(view.node)) : macro ? macro->label : "Semantic explorer";
    const auto accent = macro ? MacroColor(view.macro) : Accent;
    if (sceneProjection_) Button(browser.SceneVisible() ? "Close scene" : "Scene",
                                 left + panel - 97, 63, 83, {ActionKind::SceneProjection});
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
        Button(manual->Filters() ? "Done" : "Filters", left + 20, 181, 69, {ActionKind::ManualFilters});
        Button("Issues", left + 95, 181, 63, {ActionKind::ManualDiagnostics});
        Button("Unclassified", left + 164, 181, 109, {ActionKind::ManualUnclassified});
        if (constraints_) Button(browser.RulesVisible() ? "Done" : "Rules", left + 274, 181, 53, {ActionKind::RulePanel});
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
    return layer == EdgeLayer::Neighborhood ? neighborBundles_.Corridors() : geometry_->Bundles().Corridors();
}

void Renderer::DrawBundleEvidence(const pixie::View& view, std::size_t corridor, EdgeLayer layer) const {
    const bool neighborhood = layer == EdgeLayer::Neighborhood;
    auto draw = (neighborhood ? neighborBundles_ : geometry_->Bundles()).Draws();
    if (corridor >= draw.corridors.size()) throw std::out_of_range("No such bundle corridor");
    draw.corridors = draw.corridors.subspan(corridor, 1);
    const EdgeBuffer empty;
    if (neighborhood) edges_.Draw(view, {}, empty, empty, {}, nullptr, {}, draw);
    else edges_.Draw(view, {}, empty, empty, {}, nullptr, draw);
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

    if (const auto* anchors = Anchors()) {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            for (const auto& anchor : anchors->Points().subspan(i * AnchorPoleCount, AnchorPoleCount)) {
                const bool inspected = inspectedAnchors_ &&
                    (anchor.ref == inspectedAnchors_->exit || anchor.ref == inspectedAnchors_->entry);
                if (!anchor.connections && !inspected) continue;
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
            }
        }
    }

    if (view.node != NoItem && hierarchy.Visible(view.node)) {
        const auto& placement = Place(view.node);
        if (const auto pixel = project(placement.position)) {
            const auto camera = navigation.Camera().MakeView();
            const auto depth = -(camera.ViewMatrix() * glm::dvec4(placement.position, 1.0)).z;
            const auto radiusPixels = viewport.height * camera.ProjectionMatrix()[1][1] * placement.radius /
                (2.0 * std::max(0.001, depth - placement.radius));
            const auto opacity = std::clamp((9.0 - radiusPixels) / 4.0, 0.0, 1.0);
            if (opacity > 0.0) {
                auto color = Highlight;
                color.a = static_cast<decltype(color.a)>(255 * opacity);
                Ring(*pixel, 11, color);
            }
        }
    }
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
    for (const auto vertex : neighborhood_.vertices) {
        if (const auto pixel = project(Place(vertex).position)) Ring(*pixel, 6, Accent);
    }
    if (highlighted_) {
        const auto& edge = *highlighted_;
        const auto color = RelationColor(edge.type);
        for (const auto endpoint : {edge.from, edge.to}) {
            if (const auto point = project(Place(hierarchy.Representative(endpoint)).position)) {
                Ring(*point, 10, color);
            }
        }
        const auto label = std::string(OriginName(edge.origin)) + "  /  " + std::string(edge.type) +
            (!edge.directed ? "  /  undirected" : edge.origin == RelationOrigin::Authored ? "  /  directed" : "");
        Rect(19, size.height - 96, font_->Measure(label, 16).x + 28, 31, {30, 38, 51});
        Label(label, 33, size.height - 92, 16, color);
    }
}

void Renderer::UpdateOverlay(std::optional<VisibleRelation> highlight, const SceneHierarchy& hierarchy) {
    const auto endpoints = highlight ? std::optional(std::pair{hierarchy.Representative(highlight->from),
        hierarchy.Representative(highlight->to)}) : std::nullopt;
    inspectedAnchors_.reset();
    if (endpoints && highlight->type != "contains") {
        if (const auto* anchors = Anchors()) inspectedAnchors_ = anchors->Resolve(endpoints->first, endpoints->second);
    }
    if (highlight == highlighted_ && endpoints == highlightEndpoints_ && editedClusters_.empty()) return;
    highlightEndpoints_ = endpoints;
    highlighted_ = std::move(highlight);
    if (!highlighted_) {
        relationEdges_.Reset();
        return;
    }
    const auto& link = *highlighted_;
    const auto from = Place(endpoints->first).position;
    const auto to = Place(endpoints->second).position;
    const auto style = RelationEdgeStyle(link, EdgeLayer::Highlight);
    std::vector<EdgeSegment> segments;
    auto approach = from;
    if (connected_) {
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
    if (link.origin == RelationOrigin::Authored && link.directed) {
        AddEdgeArrow(segments, approach, to, Place(endpoints->second).radius, style);
    }
    relationEdges_.Upload(segments);
}

void Renderer::UpdateNeighborhood(Vertex origin, const ManualEditor* manual, const SceneHierarchy& hierarchy) {
    neighborhood_ = manual ? Explore(graph_, map_, manual->Overlay(), origin, manual->Query(), 768) : Neighborhood{};
    for (auto& vertex : neighborhood_.vertices) vertex = hierarchy.Representative(vertex);
    std::ranges::sort(neighborhood_.vertices);
    const auto duplicates = std::ranges::unique(neighborhood_.vertices);
    neighborhood_.vertices.erase(duplicates.begin(), duplicates.end());
    if (connected_) {
        geometry_->BuildNeighborhood(neighborhood_.edges, hierarchy, neighborEdges_, neighborBundles_);
        return;
    }
    std::vector<EdgeSegment> segments;
    segments.reserve(neighborhood_.edges.size() * 2);
    for (const auto& relation : neighborhood_.edges) {
        const auto from = hierarchy.Representative(relation.from);
        const auto to = hierarchy.Representative(relation.to);
        if (from == to && (relation.from != relation.to || relation.from != from)) continue;
        const auto a = Place(from).position;
        const auto b = Place(to).position;
        const auto style = RelationEdgeStyle(relation, EdgeLayer::Neighborhood);
        auto apex = (a + b) * 0.5;
        apex.z += relation.from == relation.to ? 4.0 : 1.4;
        apex.y += relation.from == relation.to ? 2.0 : 0.6;
        if (from == to) {
            const auto left = apex + pxVec3(1.4, 0, 0);
            apex.x -= 1.4;
            segments.push_back({pxVec3f(a), pxVec3f(left), style});
            segments.push_back({pxVec3f(left), pxVec3f(apex), style});
        } else segments.push_back({pxVec3f(a), pxVec3f(apex), style});
        segments.push_back({pxVec3f(apex), pxVec3f(b), style});
    }
    neighborEdges_.Upload(segments);
}

void Renderer::Draw(const Navigation& navigation, const SemanticBrowser& browser, pixie::FramebufferSize size,
                    const ManualEditor* manual) {
    const auto beforePrepare = TraceClock::now();
    if (trace_) trace_->ResetFrame();
    const auto viewport = navigation.Camera().Viewport();
    const auto panel = PanelWidth(size.width);
    const auto& view = browser.View();
    const auto& hierarchy = browser.Hierarchy();
    const auto revision = manual ? manual->Revision() : NoItem;
    const bool rulesVisible = constraints_ && browser.RulesVisible();
    const auto ruleRevision = rulesVisible ? constraints_->Revision() : NoItem;
    const bool rulesChanged = rulesVisible != previousRulesVisible_ || ruleRevision != previousRuleRevision_ ||
        (rulesVisible && browser.RuleScope() != previousRuleScope_);
    const auto searchRevision = rulesVisible && search_ ? search_->Revision() : NoItem;
    const auto sceneVisible = sceneProjection_ && browser.SceneVisible();
    const auto sceneChanged = hierarchy.Revision() != previousHierarchyRevision_;
    const auto relationInputsChanged = !previousView_ || manual != previousManual_ || revision != previousManualRevision_;
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty()) {
        geometry_->Update(hierarchy, manual, relationInputsChanged, editedClusters_);
        previousHierarchyRevision_ = hierarchy.Revision();
    }
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty() || rulesChanged || view != previousView_ || panel != previousWidth_ ||
        sceneVisible != previousSceneVisible_ ||
        searchRevision != previousSearchRevision_) {
        BuildPanel(browser, panel, manual);
        previousRuleRevision_ = ruleRevision;
        previousRulesVisible_ = rulesVisible;
        previousRuleScope_ = browser.RuleScope();
        previousSearchRevision_ = searchRevision;
        previousSceneVisible_ = sceneVisible;
        previousWidth_ = panel;
    }
    if (sceneChanged || relationInputsChanged || !editedClusters_.empty() || view != previousView_) {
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
        if (const auto* link = manual ? manual->Inspected() : nullptr) {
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
        UpdateOverlay(std::move(highlight), hierarchy);
        UpdateNeighborhood(view.node, manual, hierarchy);
        previousView_ = view;
        previousManual_ = manual;
        previousManualRevision_ = revision;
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
    geometry_->DrawMarkers(camera, view.node);
    const auto outlines = volumeOutlinesVisible_ ? geometry_->OutlineDraws() : std::span<const EdgeBuffer* const>{};
    edges_.Draw(camera, geometry_->EdgeDraws(), neighborEdges_, relationEdges_, outlines,
                volumeOutlinesVisible_ ? &selectionOutline_ : nullptr, geometry_->Bundles().Draws(), neighborBundles_.Draws());

    const auto beforeUi = TraceClock::now();
    if (trace_) trace_->submit3dMs = TraceElapsed(before3d);
    glViewport(0, 0, size.width, size.height);
    glDisable(GL_DEPTH_TEST);
    const pixie::View screen(pxMat4(1.0),
        glm::ortho(0.0, static_cast<double>(size.width), static_cast<double>(size.height), 0.0, -1.0, 1.0), size);
    DrawMapLabels(navigation, browser, size);
    Rect(0, 0, viewport.width, GraphHeaderHeight, {14, 22, 34});
    Rect(0, GraphHeaderHeight - 1, viewport.width, 1, {44, 57, 75});
    Label("Cat Girl Graph Explorer", 22, 20, 29, Ink);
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
            "Right drag  Look   /   Alt + right drag  Orbit   /   Middle drag  Pan   /   Wheel  Zoom   /   W/S  Up/down   /   F  Focus   /   Home   /   F1  Volumes",
            "R drag Look   /   Alt+R drag Orbit   /   M drag Pan   /   Wheel Zoom   /   W/S Up/down   /   F Focus   /   F1 Volumes",
            "R drag Look   /   Alt+R drag Orbit   /   Wheel Zoom",
            "R drag Look / Alt+R Orbit"}) {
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
    if (manual && manual->Query().depth && view.node != NoItem) {
        const auto text = std::to_string(manual->Query().depth) + " hops  /  " +
            std::to_string(neighborhood_.edges.size()) + " relations explored" + (neighborhood_.truncated ? "  /  display budget" : "");
        Label(text, 21, size.height - 72, 14, Accent);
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
