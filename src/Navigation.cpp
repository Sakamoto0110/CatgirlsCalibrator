#include "Navigation.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace explorer {
namespace {
constexpr double VerticalFov = 52.0;
constexpr double MoveReferenceDistance = 125.0;

double OverviewDistance(pixie::FramebufferSize viewport) {
    if (viewport.width <= 0 || viewport.height <= 0) return 141.0;
    const auto aspect = static_cast<double>(viewport.width) / viewport.height;
    return std::max(95.0, 153.0 / aspect);
}
}
pxVec3 Navigation::Direction() const {
    return {std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), std::cos(yaw_) * std::cos(pitch_)};
}

void Navigation::SetOverview(const Box& bounds) {
    overviewBounds_ = bounds;
    Reset();
}

void Navigation::Reset() {
    target_ = overviewBounds_ ? overviewBounds_->Center() : pxVec3(0.0);
    yaw_ = 0.10;
    pitch_ = 0.11;
    distance_ = 141.0;
    overview_ = true;
}

void Navigation::Orbit(double horizontal, double vertical) {
    if (horizontal == 0.0 && vertical == 0.0) return;
    overview_ = false;
    yaw_ = std::remainder(yaw_ - horizontal * 0.006, 2.0 * std::numbers::pi);
    pitch_ = std::clamp(pitch_ + vertical * 0.006, -1.54, 1.54);
}

void Navigation::Zoom(double amount) {
    if (amount == 0.0) return;
    overview_ = false;
    const auto limit = std::max({680.0, distance_, 4.0 * OverviewDistance(camera_.Viewport())});
    distance_ = std::clamp(distance_ * std::exp(-amount * 0.16), 0.45, limit);
}

void Navigation::Pan(double horizontal, double vertical) {
    const auto height = camera_.Viewport().height;
    if (height <= 0) return;
    const auto halfFovRadians = VerticalFov * std::numbers::pi / 360.0;
    const auto scale = 2.0 * MoveReferenceDistance * std::tan(halfFovRadians) / height;
    Move({-horizontal * scale, vertical * scale, 0.0});
}

void Navigation::Move(pxVec3 local) {
    if (local == pxVec3(0.0)) return;
    overview_ = false;
    const auto forward = -Direction();
    const auto right = glm::normalize(glm::cross(forward, pxVec3(0.0, 1.0, 0.0)));
    const auto up = glm::cross(right, forward);
    target_ += (right * local.x + up * local.y + forward * local.z) * (distance_ / MoveReferenceDistance);
}

void Navigation::Focus(const Placement& placement) {
    overview_ = false;
    target_ = placement.position;
    const auto span = placement.volume.Extent();
    distance_ = std::clamp(1.7 * std::max({span.x, span.y, span.z}), 2.0, 170.0);
}

void Navigation::Update(pixie::FramebufferSize viewport) {
    if (overview_) {
        distance_ = OverviewDistance(viewport);
        if (overviewBounds_ && viewport.width > 0 && viewport.height > 0) {
            const auto extent = overviewBounds_->Extent();
            const auto aspect = static_cast<double>(viewport.width) / viewport.height;
            const auto scale = 0.59 / std::tan(VerticalFov * std::numbers::pi / 360.0);
            distance_ = std::max(distance_, scale * std::max(extent.y, extent.x / aspect) + extent.z);
        }
    }
    camera_.SetViewport(viewport);
    camera_.SetPerspective(VerticalFov, std::max(0.015, distance_ * 0.001),
                           std::max(1600.0, distance_ + 360.0));
    camera_.LookAt(target_ + Direction() * distance_, target_);
}

void Selection::Choose(Vertex vertex) {
    current_ = vertex;
    scroll_ = 0;
}

void Selection::Clear() {
    current_.reset();
    scroll_ = 0;
}

void Selection::Parent(const Graph& graph) {
    if (current_ && graph.At(*current_).parent) Choose(*graph.At(*current_).parent);
}

void Selection::Child(const Graph& graph) {
    if (current_ && !graph.At(*current_).children.empty()) Choose(graph.At(*current_).children.front());
}

void Selection::Sibling(const Graph& graph, bool forward) {
    if (!current_ || !graph.At(*current_).parent) return;
    const auto& siblings = graph.At(*graph.At(*current_).parent).children;
    const auto offset = std::ranges::find(siblings, *current_) - siblings.begin();
    const auto count = static_cast<std::ptrdiff_t>(siblings.size());
    Choose(siblings[(offset + (forward ? 1 : count - 1)) % count]);
}

void Selection::ScrollBy(int lines, int maximum) {
    scroll_ = std::clamp(scroll_ + lines, 0, maximum);
}
}  // namespace explorer
