#pragma once

#include "Layout.hpp"

#include <pixie/render/3d/Camera3D.hpp>

namespace explorer {
class Navigation {
public:
    void Reset();
    void SetOverview(const Box& bounds);
    void Orbit(double horizontal, double vertical);
    void Zoom(double amount);
    void Pan(double horizontal, double vertical);
    void Move(pxVec3 local);
    void Focus(const Placement& placement);
    void Update(pixie::FramebufferSize viewport);
    const pixie::Camera3D& Camera() const { return camera_; }

private:
    pxVec3 Direction() const;

    pixie::Camera3D camera_;
    pxVec3 target_{0.0};
    double yaw_ = 0.10, pitch_ = 0.11, distance_ = 141.0;
    bool overview_ = true;
    std::optional<Box> overviewBounds_;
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
