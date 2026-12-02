#include "Interaction.hpp"

#include <algorithm>
#include <cmath>

namespace explorer {
void ApplyInput(const Graph& graph, const std::vector<Placement>& layout, const Renderer& renderer,
                Navigation& navigation, Selection& selection, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed) {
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
        selection.ScrollBy(-static_cast<int>(std::round(input.Scroll().y * 3)), renderer.ScrollLimit(size.height));
    }
    if (input.WasPressed(Key::PageDown)) selection.ScrollBy(12, renderer.ScrollLimit(size.height));
    if (input.WasPressed(Key::PageUp)) selection.ScrollBy(-12, renderer.ScrollLimit(size.height));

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
    if (input.WasPressed(Key::Home)) navigation.Reset();
    if (input.WasPressed(Key::Escape)) selection.Clear();
    if (input.WasPressed(Key::Up)) selection.Parent(graph);
    if (input.WasPressed(Key::Down)) selection.Child(graph);
    if (input.WasPressed(Key::Left)) selection.Sibling(graph, false);
    if (input.WasPressed(Key::Right)) selection.Sibling(graph, true);
    const std::array domainKeys{Key::Num1, Key::Num2, Key::Num3};
    for (std::size_t i = 0; i < std::min(domainKeys.size(), graph.At(graph.root).children.size()); ++i) {
        if (input.WasPressed(domainKeys[i])) selection.Choose(graph.At(graph.root).children[i]);
    }

    const pixie::FramebufferSize graphViewport{width, size.height};
    navigation.Update(graphViewport);
    if (input.WasPressed(MouseButton::Left)) {
        if (viewport) {
            const auto ray = navigation.Camera().ScreenRay(cursor);
            const auto hit = ray ? Pick(layout, *ray) : std::nullopt;
            if (hit) selection.Choose(*hit);
            else selection.Clear();
        }
        if (panel) {
            const auto target = renderer.InspectorTarget(cursor.y, selection.Scroll());
            if (target) selection.Choose(*target);
        }
    }
    if (input.WasPressed(Key::F) && selection.Current()) {
        navigation.Focus(layout[*selection.Current()]);
        navigation.Update(graphViewport);
    }
}
}  // namespace explorer
