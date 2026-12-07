#pragma once

#include "EdgePass.hpp"
#include "Navigation.hpp"

namespace explorer {
class SceneHierarchy;

struct ProjectedRegion {
    Vertex vertex;
    pxPoint center;
    double radius;
    float opacity;
};

class SemanticRegions {
public:
    explicit SemanticRegions(const Graph& graph);

    std::span<const pxVec3f> MarkerColors() const { return colors_; }
    const EdgeBuffer& Contours() const { return contours_; }
    std::span<const ProjectedRegion> Labels() const { return labels_; }
    void Invalidate() { pose_.reset(); }
    void Update(const Navigation& camera, const SceneHierarchy& hierarchy, std::span<const Placement> layout);

private:
    const Graph& graph_;
    std::vector<pxVec3f> colors_;
    std::vector<Vertex> branches_;
    std::vector<ProjectedRegion> labels_;
    std::vector<EdgeSegment> strokes_;
    EdgeBuffer contours_;
    std::optional<CameraPose> pose_;
    double fov_ = 0.0;
    pixie::FramebufferSize viewport_{};
};
}  // namespace explorer
