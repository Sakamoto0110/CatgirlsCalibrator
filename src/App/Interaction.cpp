#include "Interaction.hpp"
#include "Connections.hpp"
#include "DrawSimulation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace explorer {
void ConfigurationPanel::Show(bool visible) {
    visible_ = visible;
    ++revision_;
}

bool ConfigurationPanel::Includes(std::size_t domain) const {
    return std::ranges::find(scopes_, domain) != scopes_.end();
}

void ConfigurationPanel::ToggleScope(std::size_t domain) {
    if (!std::erase(scopes_, domain)) scopes_.push_back(domain);
    ++revision_;
}

void ConfigurationPanel::ToggleEffective() {
    effective_ = !effective_;
    ++revision_;
}

void ConfigurationPanel::IncrementSeed() {
    ++seed_;
    ++revision_;
}

void ConfigurationPanel::Run(const Graph& graph, const ConstraintSession& draft, SearchMode mode) {
    SearchQuery query;
    query.mode = mode;
    query.seed = seed_;
    if (mode == SearchMode::Count) query.maxResults = 50'000;
    for (const auto scope : scopes_) query.scopes.push_back({draft.Domains()[scope].scope, {}});
    if (effective_) query.contains = DraftLocks(draft);
    else query.locks = DraftLocks(draft);
    search_.reset();
    error_.clear();
    try {
        search_ = std::make_unique<ConfigurationSearch>(graph, draft.Catalog(), query);
    } catch (const std::invalid_argument& error) {
        error_ = error.what();
    }
    draftRevision_ = draft.Revision();
    witness_ = 0;
    ++revision_;
}

void ConfigurationPanel::Advance() {
    if (!search_ || search_->Report().stop != SearchStop::Running) return;
    search_->Advance(std::chrono::milliseconds(3));
    ++revision_;
}

void ConfigurationPanel::Cancel() {
    if (search_) search_->Cancel();
    ++revision_;
}

void ConfigurationPanel::Choose(std::size_t witness) {
    if (search_ && witness < search_->Report().witnesses.size()) {
        witness_ = witness;
        ++revision_;
    }
}

void ApplyInput(const Graph& graph, const SemanticMap& map, Renderer& renderer,
                Navigation& navigation, SemanticBrowser& browser, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed, ManualEditor* manual, std::u32string_view text,
                ConstraintSession* constraints, ConfigurationPanel* search) {
    using pixie::Key;
    using pixie::MouseButton;
    if (input.WasPressed(Key::F1)) renderer.ToggleVolumeOutlines();
    if (input.WasPressed(Key::F2)) renderer.ToggleOverviewEdges();
    const auto width = size.width - PanelWidth(size.width);
    const auto previousViewport = navigation.Camera().Viewport();
    if (previousViewport.width != width || previousViewport.height != size.height)
        navigation.Update({width, size.height});
    const auto cursor = input.Cursor();
    const auto overViewport = [&](pxPoint point) {
        return point.x >= 0 && point.x < width && point.y >= 0 && point.y < size.height - GraphFooterHeight;
    };
    auto* connections = renderer.ConnectionInspector();
    auto* draw = renderer.DrawInspector();
    const auto drawOpen = [&] { return renderer.DrawInspectorOpen(browser); };
    const auto editingSeed = [&] { return drawOpen() && draw->EditingSeed(); };
    const auto reviewing = [&] {
        return connections && !renderer.DrawInspectorActive(browser) && browser.Tab() == SidebarTab::Calibrate &&
            connections->Source() != NoItem;
    };
    const auto destinationSearch = [&] { return reviewing() && browser.DestinationSearch(); };
    const auto editingConnections = [&] {
        return reviewing() && connections->Field() != ConnectionField::None;
    };
    const auto editing = [&] {
        return browser.KeywordEditing() || editingSeed() || editingConnections() || (manual && manual->Field() != TextField::None);
    };
    const auto finishField = [&] {
        if (browser.KeywordEditing()) browser.EditKeywords(graph, {}, false, false, true, false);
        if (editingSeed()) draw->EditSeed({}, false, false, true, false);
        if (editingConnections()) connections->EditText({}, false, false, true, false);
        if (manual) manual->Blur();
    };

    const auto authoredInspection = [&] {
        const auto* link = manual ? manual->Inspected() : nullptr;
        return link ? link->id : std::string{};
    };
    const auto apply = [&](Action action) {
        if (action.kind == ActionKind::SidebarTab) {
            const auto tab = static_cast<SidebarTab>(action.index);
            if (tab == browser.Tab()) return;
            finishField();
            renderer.ShowDrawInspector(false);
            browser.SwitchTab(tab);
            if (tab == SidebarTab::Calibrate && connections && connections->Source() == NoItem)
                connections->Apply({ActionKind::ConnectionsOpen}, browser.View().node);
            return;
        }
        if (action.kind == ActionKind::SidebarTools) {
            finishField();
            browser.CloseKeywords();
            browser.ShowTools(!browser.ToolsVisible());
            return;
        }
        if (action.kind == ActionKind::SourceDetails) {
            browser.ToggleSourceDetails();
            return;
        }
        if (action.kind == ActionKind::KeywordScope) {
            finishField();
            browser.ToggleSearchScope();
            return;
        }
        if (action.kind == ActionKind::KeywordSearch) {
            if (browser.KeywordEditing() || (editingConnections() && connections->Field() == ConnectionField::Search))
                return;
            finishField();
            if (drawOpen()) {
                browser.BeginKeywords();
                return;
            }
            if (destinationSearch()) {
                browser.CloseKeywords();
                connections->Apply({ActionKind::ConnectionsSearch}, connections->Source());
            } else {
                browser.BeginKeywords();
            }
            return;
        }
        if (action.kind == ActionKind::KeywordPage) {
            browser.SetKeywordPage(action.index);
            return;
        }
        if (action.kind == ActionKind::KeywordResult) {
            browser.CloseKeywords();
            action.kind = ActionKind::Select;
        }
        if (action.kind == ActionKind::Back) {
            if (editing()) { finishField(); return; }
            if (browser.KeywordsVisible()) { browser.CloseKeywords(); return; }
            if (drawOpen()) {
                renderer.ShowDrawInspector(false);
                browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
                return;
            }
            if (browser.ToolsVisible()) { browser.ShowTools(false); return; }
            if (reviewing() && connections->Link()) {
                if (connections->HasPendingReview()) connections->ExplainPendingReview();
                else connections->Apply({ActionKind::ConnectionsCancel}, connections->Source());
                return;
            }
            if (browser.Tab() == SidebarTab::Inspect && manual && (manual->Filters() || manual->Library() ||
                manual->Diagnostics() || manual->Unclassified() || manual->RevisionView())) {
                manual->LeaveDetails();
                browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
                return;
            }
            if (browser.Tab() == SidebarTab::Inspect && browser.RulesVisible()) {
                if (search && search->Visible()) search->Show(false);
                else browser.ShowRules(false);
                browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
                return;
            }
            if (browser.TabBack()) {
                browser.Apply(map, graph, action);
                return;
            }
        }
        if (browser.KeywordsVisible()) browser.CloseKeywords();
        if (action.kind >= ActionKind::DrawOpen) {
            if (!draw) return;
            finishField();
            if (action.kind == ActionKind::DrawOpen) {
                if (drawOpen()) renderer.ShowDrawInspector(false);
                else {
                    browser.SwitchTab(SidebarTab::Calibrate);
                    browser.ShowTools(false);
                    renderer.ShowDrawInspector(true);
                    if (!draw->HasResult()) draw->Apply({ActionKind::DrawRun});
                }
            } else if (action.kind == ActionKind::DrawFocus) {
                if (const auto bounds = renderer.DrawBounds(browser.Hierarchy(), action.index))
                    navigation.Focus({bounds->Center(), *bounds, 0.0, 0});
                return;
            } else draw->Apply(action);
            if (action.kind != ActionKind::DrawSeed) browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind >= ActionKind::ConnectionsOpen) {
            if (!connections) return;
            if (action.kind == ActionKind::ConnectionsImported || action.kind == ActionKind::ConnectionsEndpoint) {
                finishField();
                browser.ShowTools(false);
                if (manual) manual->LeaveDetails();
                if (action.kind == ActionKind::ConnectionsImported && connections->Source() != browser.View().node)
                    browser.Apply(map, graph, {ActionKind::Select, connections->Source()}, &navigation);
                const auto kind = action.kind == ActionKind::ConnectionsImported ? ActionKind::Relation : ActionKind::Select;
                browser.Apply(map, graph, {kind, action.index}, &navigation);
            } else {
                if (action.kind == ActionKind::ConnectionsOpen) {
                    finishField();
                    browser.SwitchTab(SidebarTab::Calibrate);
                }
                connections->Apply(action, action.kind == ActionKind::ConnectionsOpen ? browser.View().node : connections->Source());
                if (ConnectionWeightEditingAvailable && action.kind == ActionKind::ConnectionsView && !browser.DestinationSearch())
                    browser.ToggleSearchScope();
            }
            if (action.kind != ActionKind::ConnectionsWeight && action.kind != ActionKind::ConnectionsSearch &&
                action.kind != ActionKind::ConnectionsType && action.kind != ActionKind::ConnectionsDetails)
                browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind == ActionKind::DismissRelation) {
            if (manual && manual->Inspected()) manual->Apply(action, browser.View().node, graph, map);
            browser.Apply(map, graph, action);
            return;
        }
        if (action.kind == ActionKind::ResetCluster) {
            renderer.ResetCluster(action.index);
            return;
        }
        if (action.kind == ActionKind::ResetClusters) {
            renderer.ResetClusters();
            return;
        }
        if (action.kind >= ActionKind::WeightedPanel) {
            if (action.kind == ActionKind::WeightedPanel) {
                browser.SwitchTab(SidebarTab::Calibrate);
                browser.ShowScene(!browser.SceneVisible());
                browser.ShowRules(false);
            } else if (action.kind == ActionKind::WeightedVertex) {
                browser.ShowScene(false);
                if (manual) manual->LeaveDetails();
                browser.Apply(map, graph, {ActionKind::Select, action.index}, &navigation);
            } else renderer.ApplyWeightedAction(action);
            if (action.kind != ActionKind::WeightedContribution)
                browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind == ActionKind::SceneProjection) {
            browser.SwitchTab(SidebarTab::Inspect);
            browser.ShowScene(!browser.SceneVisible());
            browser.ShowRules(false);
            browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind >= ActionKind::SearchPanel) {
            if (!search || !constraints) return;
            switch (action.kind) {
            case ActionKind::SearchPanel: search->Show(!search->Visible()); break;
            case ActionKind::SearchScope: search->ToggleScope(action.index); break;
            case ActionKind::SearchEffective: search->ToggleEffective(); break;
            case ActionKind::SearchSeed: search->IncrementSeed(); break;
            case ActionKind::SearchRun: search->Run(graph, *constraints, static_cast<SearchMode>(action.index)); break;
            case ActionKind::SearchCancel: search->Cancel(); break;
            case ActionKind::SearchWitness: search->Choose(action.index); break;
            default: break;
            }
            if (action.kind == ActionKind::SearchPanel || action.kind == ActionKind::SearchRun ||
                action.kind == ActionKind::SearchWitness) browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind >= ActionKind::RulePanel) {
            if (!constraints) return;
            if (action.kind == ActionKind::RulePanel) {
                browser.SwitchTab(SidebarTab::Inspect);
                if (manual) manual->LeaveDetails();
                browser.ShowScene(false);
                browser.ShowRules(!browser.RulesVisible());
                if (search) search->Show(false);
            } else if (action.kind == ActionKind::RuleScopes || action.kind == ActionKind::RuleScope) {
                browser.SetRuleScope(action.kind == ActionKind::RuleScopes ? NoItem : action.index);
            } else if (action.kind == ActionKind::RuleToggle) {
                if (constraints->Toggle(browser.RuleScope(), action.index))
                    browser.Apply(map, graph, {ActionKind::Select, action.index}, &navigation);
            } else if (action.kind == ActionKind::RuleSource) {
                browser.ShowRules(false);
                browser.Apply(map, graph, {ActionKind::Select, action.index}, &navigation);
            }
            browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind == ActionKind::ToggleBranch) {
            browser.Apply(map, graph, action);
            return;
        }
        if (action.kind == ActionKind::FollowScene || action.kind == ActionKind::FollowFrom || action.kind == ActionKind::FollowTo) {
            const bool refocus = action.kind == ActionKind::FollowScene;
            auto target = action.index;
            if (!refocus) {
                const auto& edge = graph.edges.at(action.index);
                target = action.kind == ActionKind::FollowFrom ? edge.from : edge.to;
            }
            const auto inspected = authoredInspection();
            if (manual) manual->LeaveDetails();
            browser.Apply(map, graph, {ActionKind::Select, target}, &navigation, inspected);
            if (refocus) navigation.Focus(renderer.Place(target));
            return;
        }
        if (manual && action.kind >= ActionKind::ManualLibrary) {
            browser.SwitchTab(SidebarTab::Inspect);
            if (action.kind == ActionKind::ManualLibrary || action.kind == ActionKind::ManualDiagnostics ||
                action.kind == ActionKind::ManualUnclassified || action.kind == ActionKind::ManualRevision)
                browser.ShowTools(false);
            browser.ShowRules(false);
            if (action.kind == ActionKind::ManualInspect && !manual->Inspected()) {
                if (browser.View().relation != NoItem) browser.Apply(map, graph, {ActionKind::DismissRelation});
                browser.BeginAuthoredInspection();
            }
            const auto inspected = action.kind == ActionKind::ManualFrom || action.kind == ActionKind::ManualTo
                ? authoredInspection() : std::string{};
            const auto target = manual->Apply(action, browser.View().node, graph, map);
            if (target) browser.Apply(map, graph, {ActionKind::Select, *target}, &navigation, inspected);
            browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind != ActionKind::Focus) {
            if (manual) manual->LeaveDetails();
            const auto restored = browser.Apply(map, graph, action, &navigation);
            if (manual && !restored.empty() && AllowsOrigin(manual->Filter(), RelationOrigin::Authored)) {
                const auto& links = manual->Overlay().Links();
                const auto found = std::ranges::find(links, restored, &ManualLink::id);
                if (found != links.end()) manual->Apply({ActionKind::ManualInspect, static_cast<std::size_t>(found - links.begin())},
                                                        browser.View().node, graph, map);
            }
            return;
        }
        const auto& view = browser.View();
        if (view.node != NoItem) {
            navigation.Focus(renderer.Place(view.node));
        } else if (view.macro != NoItem) {
            const auto& groups = map.Macros().at(view.macro).groups;
            std::optional<Box> bounds;
            for (std::size_t i = 0; i < groups.size(); ++i) {
                if (view.group != NoItem && view.group != i) continue;
                for (const auto vertex : groups[i].anchors) {
                    const auto& volume = renderer.Place(vertex).volume;
                    if (bounds) {
                        bounds->low = glm::min(bounds->low, volume.low);
                        bounds->high = glm::max(bounds->high, volume.high);
                    } else bounds = volume;
                }
            }
            if (bounds) navigation.Focus({bounds->Center(), *bounds, 0.0, 0});
        }
    };

    const auto click = [&](pxPoint point) {
        if (const auto action = renderer.Target(point)) apply(*action);
        else if (overViewport(point) && point.y >= GraphHeaderHeight) {
            navigation.Update({width, size.height});
            const auto ray = navigation.Camera().ScreenRay(point);
            const auto vertex = ray ? renderer.PickVertex(*ray, browser.Hierarchy()) : std::nullopt;
            if (vertex) apply({ActionKind::Select, *vertex});
            else apply({ActionKind::Overview});
        } else if (manual) manual->Blur();
    };
    const bool focusLost = std::ranges::any_of(input.Events(), [](const auto& event) {
        const auto* focus = std::get_if<pixie::InputFocusEvent>(&event);
        return focus && !focus->focused;
    });
    if (focusLost) {
        renderer.EndClusterDrag(true);
        renderer.EndConnectionWeightDrag();
    }
    auto& sidebarPress = browser.SidebarBackPress();
    if (focusLost) sidebarPress.reset();
    bool clusterGesture = renderer.DraggingCluster();
    bool weightGesture = renderer.DraggingConnectionWeight();
    bool rightDrag = input.AtUpdateStart().IsDown(MouseButton::Right);
    const auto inSidebar = [&](pxPoint point) { return point.x >= width && point.x < size.width; };
    double inspectorScroll = 0.0;
    for (const auto& event : input.Events()) {
        if (const auto* button = std::get_if<pixie::MouseButtonEvent>(&event)) {
            if (button->button == MouseButton::Right) {
                rightDrag = !button->Released();
                const bool plain = !pixie::HasModifier(button->modifiers, pixie::InputModifiers::Alt) &&
                    !pixie::HasModifier(button->modifiers, pixie::InputModifiers::Control) &&
                    !pixie::HasModifier(button->modifiers, pixie::InputModifiers::Shift);
                if (button->Pressed() && plain && inSidebar(button->position) && !focusLost &&
                    !clusterGesture && !weightGesture && !editing() && !browser.ToolsVisible() &&
                    !input.IsDown(MouseButton::Left) && !input.IsDown(MouseButton::Middle))
                    sidebarPress = button->position;
                if (button->Released()) {
                    if (sidebarPress && plain && inSidebar(button->position) &&
                        glm::length(button->position - *sidebarPress) <= 4.0) apply({ActionKind::Back});
                    sidebarPress.reset();
                }
            } else {
                sidebarPress.reset();
            }
            if (button->button == MouseButton::Left && !focusLost) {
                if (button->Pressed()) {
                    if (reviewing() && renderer.BeginConnectionWeightDrag(button->position)) weightGesture = true;
                    else if (!editing() && renderer.BeginClusterDrag(button->position)) clusterGesture = true;
                    else click(button->position);
                } else if (button->Released() && renderer.DraggingConnectionWeight()) {
                    renderer.DragConnectionWeight(button->position);
                    renderer.EndConnectionWeightDrag();
                } else if (button->Released() && renderer.DraggingCluster()) {
                    renderer.DragCluster(button->position, pixie::HasModifier(button->modifiers, pixie::InputModifiers::Shift), navigation);
                    if (const auto source = renderer.EndClusterDrag()) apply({ActionKind::Select, *source});
                }
            }
        } else if (const auto* motion = std::get_if<pixie::MouseMoveEvent>(&event)) {
            if (sidebarPress && glm::length(motion->position - *sidebarPress) > 4.0) sidebarPress.reset();
            if (renderer.DraggingConnectionWeight()) renderer.DragConnectionWeight(motion->position);
            if (rightDrag && !focusLost && !clusterGesture && !weightGesture && overViewport(motion->position)) {
                if (pixie::HasModifier(motion->modifiers, pixie::InputModifiers::Alt))
                    navigation.Orbit(motion->delta.x, motion->delta.y);
                else
                    navigation.Look(motion->delta.x, motion->delta.y);
            }
        } else if (const auto* wheel = std::get_if<pixie::MouseScrollEvent>(&event)) {
            if (weightGesture) continue;
            if (overViewport(wheel->position)) {
                if (renderer.DraggingCluster()) continue;
                const auto handle = renderer.ClusterHandle(wheel->position);
                if (handle && pixie::HasModifier(wheel->modifiers, pixie::InputModifiers::Alt)) {
                    if (!editing()) renderer.ScaleCluster(*handle, wheel->offset.y);
                } else if (pixie::HasModifier(wheel->modifiers, pixie::InputModifiers::Control)) {
                    if (!editing() && wheel->position.y >= GraphHeaderHeight)
                        navigation.AdjustVerticalFov(wheel->offset.y);
                } else navigation.Zoom(wheel->offset.y);
            } else if (wheel->position.x >= width && wheel->position.x < size.width) {
                inspectorScroll += wheel->offset.y;
            }
        } else if (const auto* key = std::get_if<pixie::KeyEvent>(&event);
                   !editing() && key && key->Pressed() && key->key == Key::Num0 &&
                   pixie::HasModifier(key->modifiers, pixie::InputModifiers::Control)) {
            navigation.ResetVerticalFov();
        }
    }
    const auto fly = input.IsDown(Key::LeftShift) || input.IsDown(Key::RightShift);
    if (renderer.DraggingCluster()) {
        if (input.IsDown(MouseButton::Left)) renderer.DragCluster(cursor, fly, navigation);
        else renderer.EndClusterDrag(true);
    }
    if (!clusterGesture && !weightGesture && overViewport(cursor)) {
        const auto delta = input.CursorMoved();
        if (input.IsDown(MouseButton::Middle)) navigation.Pan(delta.x, delta.y);
    }
    if (inspectorScroll != 0.0)
        browser.ScrollBy(-static_cast<int>(std::round(inspectorScroll * 3)), renderer.ScrollLimit());
    if (input.WasPressed(Key::PageDown)) browser.ScrollBy(12, renderer.ScrollLimit());
    if (input.WasPressed(Key::PageUp)) browser.ScrollBy(-12, renderer.ScrollLimit());
    const auto control = input.IsDown(Key::LeftControl) || input.IsDown(Key::RightControl);
    const bool find = std::ranges::any_of(input.Events(), [](const auto& event) {
        const auto* key = std::get_if<pixie::KeyEvent>(&event);
        return key && key->Pressed() && key->key == Key::F &&
            pixie::HasModifier(key->modifiers, pixie::InputModifiers::Control);
    });
    if (find) {
        apply({ActionKind::KeywordSearch});
        navigation.Update({width, size.height});
        return;
    }
    if (editing()) {
        if (browser.KeywordEditing()) {
            browser.EditKeywords(graph, control ? std::u32string_view{} : text, input.WasPressed(Key::Backspace),
                control && input.WasPressed(Key::A), input.WasPressed(Key::Enter), input.WasPressed(Key::Escape));
        } else if (editingSeed()) {
            draw->EditSeed(control ? std::u32string_view{} : text, input.WasPressed(Key::Backspace),
                control && input.WasPressed(Key::A), input.WasPressed(Key::Enter), input.WasPressed(Key::Escape));
        } else if (editingConnections()) {
            connections->EditText(control ? std::u32string_view{} : text, input.WasPressed(Key::Backspace),
                control && input.WasPressed(Key::A), input.WasPressed(Key::Enter), input.WasPressed(Key::Escape));
        } else {
            if (control && input.WasPressed(Key::A)) manual->ClearText();
            if (input.WasPressed(Key::Backspace)) manual->Backspace();
            if (!control) manual->Type(text);
            if (input.WasPressed(Key::Enter) || input.WasPressed(Key::Escape)) manual->Blur();
        }
        navigation.Update({width, size.height});
        return;
    }

    const auto down = [&](Key key) { return static_cast<int>(input.IsDown(key)); };
    const auto seconds = std::clamp(elapsed, 0.0, 0.1);
    const auto up = down(Key::E) || (!fly && down(Key::W));
    const auto downwards = down(Key::Q) || (!fly && down(Key::S));
    const auto vertical = static_cast<int>(up) - static_cast<int>(downwards);
    const auto forward = fly ? down(Key::W) - down(Key::S) : 0;
    navigation.Move(pxVec3(down(Key::D) - down(Key::A), vertical, forward) * (38.0 * seconds));
    if (input.WasPressed(Key::Home)) {
        apply({ActionKind::Overview});
        renderer.ResetNavigation(navigation);
    }
    if (input.WasPressed(Key::Escape)) apply({ActionKind::Overview});
    if (input.WasPressed(Key::Backspace)) apply({ActionKind::Back});
    if (input.WasPressed(Key::F)) apply({ActionKind::Focus});
    if (input.WasPressed(Key::T)) {
        if (const auto target = renderer.FollowTarget(browser)) apply({ActionKind::FollowScene, *target});
    }
    const auto node = browser.View().node;
    if (node != NoItem) {
        if (input.WasPressed(Key::X)) apply({ActionKind::ToggleBranch, node});
        const auto& selected = graph.At(node);
        if (input.WasPressed(Key::Up) && selected.parent) apply({ActionKind::Select, *selected.parent});
        if (input.WasPressed(Key::Down) && !selected.children.empty()) apply({ActionKind::Select, selected.children.front()});
        if (input.WasPressed(Key::Left) || input.WasPressed(Key::Right)) {
            Selection traversal;
            traversal.Choose(node);
            traversal.Sibling(graph, input.WasPressed(Key::Right));
            if (traversal.Current() != node) apply({ActionKind::Select, *traversal.Current()});
        }
    }
    const std::array macroKeys{Key::Num1, Key::Num2, Key::Num3, Key::Num4, Key::Num5, Key::Num6, Key::Num7, Key::Num8};
    for (std::size_t i = 0; i < std::min(macroKeys.size(), map.Macros().size()); ++i) {
        if (input.WasPressed(macroKeys[i])) apply({ActionKind::Macro, i});
    }
    navigation.Update({width, size.height});
}
}  // namespace explorer
