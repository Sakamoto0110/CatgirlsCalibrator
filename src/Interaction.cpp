#include "Interaction.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace explorer {
void ApplyInput(const Graph& graph, const SemanticMap& map, const Renderer& renderer,
                Navigation& navigation, SemanticBrowser& browser, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed, ManualEditor* manual, std::u32string_view text) {
    using pixie::Key;
    using pixie::MouseButton;
    const auto width = size.width - PanelWidth(size.width);
    const auto cursor = input.Cursor();
    const auto viewport = cursor.x >= 0 && cursor.x < width && cursor.y >= 0 && cursor.y < size.height - 54;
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

    const auto apply = [&](Action action) {
        if (manual && action.kind >= ActionKind::ManualLibrary) {
            const auto target = manual->Apply(action, browser.View().node, graph, map);
            if (target) browser.Apply(map, graph, {ActionKind::Select, *target});
            browser.ScrollBy(-browser.Scroll(), renderer.ScrollLimit());
            return;
        }
        if (action.kind != ActionKind::Focus) {
            if (manual) manual->LeaveDetails();
            browser.Apply(map, graph, action);
            return;
        }
        const auto& view = browser.View();
        if (view.node != NoItem) {
            const auto& place = map.Place(view.node);
            auto focus = place;
            focus.volume = {place.position - pxVec3(8), place.position + pxVec3(8)};
            navigation.Focus(focus);
        } else if (view.macro != NoItem) {
            navigation.Focus(map.Macros().at(view.macro).placement);
        }
    };


    if (input.WasPressed(MouseButton::Left)) {
        if (const auto action = renderer.Target(cursor)) apply(*action);
        else if (manual) manual->Blur();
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
        navigation.Reset();
        apply({ActionKind::Overview});
    }
    if (input.WasPressed(Key::Escape)) apply({ActionKind::Overview});
    if (input.WasPressed(Key::Backspace)) apply({ActionKind::Back});
    if (input.WasPressed(Key::F)) apply({ActionKind::Focus});
    const auto node = browser.View().node;
    if (node != NoItem) {
        const auto& selected = graph.At(node);
        if (input.WasPressed(Key::Up) && selected.parent) apply({ActionKind::Select, *selected.parent});
        if (input.WasPressed(Key::Down) && !selected.children.empty()) apply({ActionKind::Select, selected.children.front()});
    }
    const std::array macroKeys{Key::Num1, Key::Num2, Key::Num3, Key::Num4, Key::Num5, Key::Num6, Key::Num7, Key::Num8};
    for (std::size_t i = 0; i < std::min(macroKeys.size(), map.Macros().size()); ++i) {
        if (input.WasPressed(macroKeys[i])) apply({ActionKind::Macro, i});
    }
    navigation.Update({width, size.height});
}
}  // namespace explorer
