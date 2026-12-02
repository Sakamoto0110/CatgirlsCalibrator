#pragma once

#include "Renderer.hpp"

#include <pixie/platform/Input.hpp>

namespace explorer {
void ApplyInput(const Graph& graph, const std::vector<Placement>& layout, const Renderer& renderer,
                Navigation& navigation, Selection& selection, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed);
}  // namespace explorer
