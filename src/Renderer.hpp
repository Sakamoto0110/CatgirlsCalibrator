#pragma once

#include "Navigation.hpp"

#include <pixie/render/2d/ShapeRenderer.hpp>
#include <pixie/render/2d/TextRenderer.hpp>
#include <pixie/render/3d/MeshRenderer3D.hpp>

#include <array>
#include <string_view>

namespace explorer {
int PanelWidth(int framebufferWidth);

struct InspectorRow {
    std::string text;
    pxColorRgba color;
    std::optional<Vertex> target;
};

class Renderer {
public:
    Renderer(const Graph& graph, const std::vector<Placement>& layout);
    ~Renderer();
    void Draw(const Navigation& navigation, const Selection& selection, pixie::FramebufferSize size);
    std::optional<Vertex> InspectorTarget(double y, int scroll) const;
    int ScrollLimit(int height) const;

private:
    void LayoutInspector(std::optional<Vertex> selected, int width);
    void DrawInspector(const Selection& selection, pixie::FramebufferSize size);
    void Label(std::string_view string, double x, double y, int size, pxColorRgba color);
    void Rect(double x, double y, double w, double h, pxColorRgba color);

    const Graph& graph_;
    const std::vector<Placement>& layout_;
    pixie::MeshRenderer3D meshRenderer_;
    std::array<pixie::MeshBuffer3D, 10> meshes_;
    std::vector<pixie::MeshDraw3D> draws_;
    pixie::MeshBuffer3D selectionVolume_;
    pixie::ShapeRenderer shapes_;
    pixie::SpriteRenderer sprites_;
    pixie::TextRenderer text_;
    std::optional<pixie::Font> font_;
    std::vector<InspectorRow> rows_;
    std::optional<Vertex> previousSelection_;
    int previousPanelWidth_ = 0;
    std::string summary_;
};

void CaptureFrame(const std::filesystem::path& file, pixie::FramebufferSize size);
}  // namespace explorer
