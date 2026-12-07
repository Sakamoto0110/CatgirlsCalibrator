#pragma once

#include "Renderer.hpp"

#include <nlohmann/json.hpp>
#include <pixie/platform/Window.hpp>

namespace explorer {
void BenchmarkModel(const Graph& graph, const SemanticMap& map, const LinkOverlay& overlay,
                    nlohmann::json& report);
void BenchmarkGraphics(const Graph& graph, const SemanticMap& map, LinkOverlay& overlay,
                       pixie::Window& window, Renderer& renderer, ScaleRenderTrace& trace, nlohmann::json& report);
}  // namespace explorer
