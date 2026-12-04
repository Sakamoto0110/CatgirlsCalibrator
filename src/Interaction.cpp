#include "Interaction.hpp"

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

void ApplyInput(const Graph& graph, const SemanticMap& map, const Renderer& renderer,
                Navigation& navigation, SemanticBrowser& browser, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed, ManualEditor* manual, std::u32string_view text,
                ConstraintSession* constraints, ConfigurationPanel* search) {
    using pixie::Key;
    using pixie::MouseButton;
    const auto width = size.width - PanelWidth(size.width);
    const auto cursor = input.Cursor();
    const auto viewport = cursor.x >= 0 && cursor.x < width && cursor.y >= 0 && cursor.y < size.height - GraphFooterHeight;
    const auto panel = cursor.x >= width && cursor.x < size.width;
    if (viewport) {
        const auto delta = input.CursorMoved();
        if (input.IsDown(MouseButton::Right)) navigation.Orbit(delta.x, delta.y);
        if (input.IsDown(MouseButton::Middle)) navigation.Pan(delta.x, delta.y);
        navigation.Zoom(input.Scroll().y);
    }
    if (panel && input.Scroll().y != 0) {
        browser.ScrollBy(-static_cast<int>(std::round(input.Scroll().y * 3)), renderer.ScrollLimit());
    }
    if (input.WasPressed(Key::PageDown)) browser.ScrollBy(12, renderer.ScrollLimit());
    if (input.WasPressed(Key::PageUp)) browser.ScrollBy(-12, renderer.ScrollLimit());

    const auto authoredInspection = [&] {
        const auto* link = manual ? manual->Inspected() : nullptr;
        return link ? link->id : std::string{};
    };
    const auto apply = [&](Action action) {
        if (action.kind == ActionKind::SceneProjection) {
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
            browser.ShowRules(false);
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

    if (input.WasPressed(MouseButton::Left)) {
        if (const auto action = renderer.Target(cursor)) apply(*action);
        else if (viewport && cursor.y >= GraphHeaderHeight) {
            navigation.Update({width, size.height});
            const auto ray = navigation.Camera().ScreenRay(cursor);
            const auto vertex = ray ? renderer.PickVertex(*ray, browser.Hierarchy()) : std::nullopt;
            if (vertex) apply({ActionKind::Select, *vertex});
            else apply({ActionKind::Overview});
        } else if (manual) manual->Blur();
    }
    if (manual && manual->Field() != TextField::None) {
        const auto control = input.IsDown(Key::LeftControl) || input.IsDown(Key::RightControl);
        if (control && input.WasPressed(Key::A)) manual->ClearText();
        if (input.WasPressed(Key::Backspace)) manual->Backspace();
        if (!control) manual->Type(text);
        if (input.WasPressed(Key::Enter) || input.WasPressed(Key::Escape)) manual->Blur();
        navigation.Update({width, size.height});
        return;
    }

    const auto down = [&](Key key) { return static_cast<int>(input.IsDown(key)); };
    const auto seconds = std::clamp(elapsed, 0.0, 0.1);
    const auto forward = down(Key::W) - down(Key::S);
    const auto fly = input.IsDown(Key::LeftShift) || input.IsDown(Key::RightShift);
    if (!fly) {
        const auto tap = static_cast<int>(input.WasPressed(Key::W)) -
                         static_cast<int>(input.WasPressed(Key::S));
        // Give taps a visible step even if the remote keyboard releases them within one frame.
        navigation.Zoom(0.65 * tap + 8.0 * seconds * forward);
    }
    navigation.Move(pxVec3(down(Key::D) - down(Key::A), down(Key::E) - down(Key::Q),
                          fly ? forward : 0) * (38.0 * seconds));
    if (input.WasPressed(Key::Home)) {
        apply({ActionKind::Overview});
        navigation.Reset();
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
