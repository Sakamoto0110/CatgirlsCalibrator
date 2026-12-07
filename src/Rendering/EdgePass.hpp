#pragma once

#include "RelationView.hpp"

#include <pixie/pxColorRgba.hpp>
#include <pixie/math/pxVec.hpp>
#include <pixie/render/View.hpp>
#include <pixie/render/gl/ShaderProgram.hpp>

#include <span>

namespace explorer {
enum class EdgeLayer { Base, Incident, Highlight };

struct EdgeStyle {
    glm::vec4 colorWidth;  // RGB and core width in framebuffer pixels
    glm::vec4 treatment;   // opacity, halo opacity, dash flag, arrow arm sign
};

struct EdgeSegment {
    pxVec3f from, to;
    EdgeStyle style;
};

struct BundleStrand {
    EdgeSegment edge;
    pxVec3f lane;
};

struct BundleCorridor {
    pxVec3f exit, entry;
    float fullDetailDistance;
    std::size_t first, count;
};

struct BundleDetail {
    float distantFraction, strandLimit, colorScale, opacityScale;
    std::size_t submitted;
    int stepsPerLeg;
};

BundleDetail BundleDetailAt(const BundleCorridor& corridor, const pixie::View& view, EdgeLayer layer = EdgeLayer::Base);
pxColorRgba RelationColor(std::string_view type);
EdgeStyle StructuralEdgeStyle();
EdgeStyle IncidentStructuralEdgeStyle(std::size_t degree);
EdgeStyle RelationEdgeStyle(const VisibleRelation& relation, EdgeLayer layer);
EdgeStyle WeightedEdgeStyle(EdgeStyle style, double weight);
void AddEdgeArrow(std::vector<EdgeSegment>& segments, pxVec3 approach, pxVec3 target, double radius, EdgeStyle style);
pxVec3 AddEdgeLoop(std::vector<EdgeSegment>& segments, pxVec3 center, double radius, EdgeStyle style);

class EdgeBuffer {
public:
    EdgeBuffer() = default;
    EdgeBuffer(const EdgeBuffer&) = delete;
    EdgeBuffer& operator=(const EdgeBuffer&) = delete;
    ~EdgeBuffer();

    void Upload(std::span<const EdgeSegment> segments);
    void Reset();
    bool Empty() const { return count_ == 0; }
    std::size_t Size() const { return count_; }

private:
    friend class EdgePass;
    GLuint buffer_ = 0;
    GLsizei count_ = 0;
};

class EdgeBundles {
public:
    struct DrawBuffer {
        GLuint buffer = 0;
        std::span<const BundleCorridor> corridors{};
    };

    EdgeBundles() = default;
    EdgeBundles(const EdgeBundles&) = delete;
    EdgeBundles& operator=(const EdgeBundles&) = delete;
    ~EdgeBundles();

    void Upload(std::span<const BundleStrand> strands, std::vector<BundleCorridor> corridors);
    std::span<const BundleCorridor> Corridors() const { return corridors_; }
    DrawBuffer Draws() const { return {buffer_, corridors_}; }
    std::size_t CpuBytes() const { return corridors_.capacity() * sizeof(BundleCorridor); }

private:
    friend class EdgePass;
    GLuint buffer_ = 0;
    std::vector<BundleCorridor> corridors_;
};

class EdgePass {
public:
    EdgePass();
    EdgePass(const EdgePass&) = delete;
    EdgePass& operator=(const EdgePass&) = delete;
    ~EdgePass();

    void Draw(const pixie::View& view, std::span<const EdgeBuffer* const> base,
              const EdgeBuffer& incident, const EdgeBuffer& highlight,
              std::span<const EdgeBuffer* const> outlines = {}, const EdgeBuffer* selectedOutline = nullptr,
              EdgeBundles::DrawBuffer bundles = {}, EdgeBundles::DrawBuffer incidentBundles = {},
              EdgeBundles::DrawBuffer highlightBundle = {}, bool directedHighlight = false) const;

private:
    pixie::ShaderProgram program_, bundleProgram_;
    GLuint array_ = 0, bundleArray_ = 0;
};
}  // namespace explorer
