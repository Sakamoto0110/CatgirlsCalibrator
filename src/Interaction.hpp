#pragma once

#include "Renderer.hpp"

#include <pixie/platform/Input.hpp>

namespace explorer {
void ApplyInput(const Graph& graph, const SemanticMap& map, const Renderer& renderer,
                Navigation& navigation, SemanticBrowser& browser, const pixie::Input& input,
                pixie::FramebufferSize size, double elapsed,
                ManualEditor* manual = nullptr, std::u32string_view text = {},
                ConstraintSession* constraints = nullptr, ConfigurationPanel* search = nullptr);
}  // namespace explorer
