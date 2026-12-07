#pragma once

#include "Layout.hpp"

#include <pixie/render/3d/Camera3D.hpp>

namespace explorer {
struct CameraPose {
    pxVec3 target;
    double yaw, pitch, distance;
    bool overview;
    std::optional<pxVec3> eye;
    bool operator==(const CameraPose&) const = default;
};

class Navigation {
public:
    static constexpr double DefaultVerticalFov = 52.0;

    Navigation() = default;
    Navigation(std::optional<Box> overviewBounds, int topInset, int bottomInset);
    void Reset();
    void ResetOverview(std::optional<Box> bounds) { overviewBounds_ = bounds; Reset(); }
    void Look(double horizontal, double vertical);
    void Orbit(double horizontal, double vertical);
    void Zoom(double amount);
    void AdjustVerticalFov(double notches);
    void ResetVerticalFov();
    void Pan(double horizontal, double vertical);
    void Move(pxVec3 local);
    pxVec3 DragOffset(pxVec3 anchor, pxVec2 pixels, bool depth) const;
    void Focus(const Placement& placement);
    CameraPose Pose() const { return {target_, yaw_, pitch_, distance_, overview_, eye_}; }
    void Restore(const CameraPose& pose);
    void Update(pixie::FramebufferSize viewport);
    double VerticalFov() const { return verticalFov_; }
    const pixie::Camera3D& Camera() const { return camera_; }

private:
    pxVec3 Direction() const;
    pxVec3 EyePosition() const;
    void Turn(double horizontal, double vertical);
    void SetVerticalFov(double degrees);
    void FitOverview(pixie::FramebufferSize viewport);
    void FitBounds(const Box& bounds, pixie::FramebufferSize viewport, double minimumDistance);

    pixie::Camera3D camera_;
    std::optional<Box> overviewBounds_;
    int topInset_ = 0, bottomInset_ = 0;
    pxVec3 target_{0.0};
    // Free look retains the exact eye while the target moves around it.
    std::optional<pxVec3> eye_;
    double yaw_ = 0.11, pitch_ = 0.24, distance_ = 141.0;
    double verticalFov_ = DefaultVerticalFov;
    bool overview_ = true;
};

class Selection {
public:
    void Choose(Vertex vertex);
    void Clear();
    void Parent(const Graph& graph);
    void Child(const Graph& graph);
    void Sibling(const Graph& graph, bool forward);
    std::optional<Vertex> Current() const { return current_; }
    int Scroll() const { return scroll_; }
    void ScrollBy(int lines, int maximum);

private:
    std::optional<Vertex> current_;
    int scroll_ = 0;
};
}  // namespace explorer
