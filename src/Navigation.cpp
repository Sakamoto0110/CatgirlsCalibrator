#include "Navigation.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace explorer {
namespace {
constexpr double MinVerticalFov = 25.0, MaxVerticalFov = 90.0;
constexpr double DegreesPerNotch = 3.0;
constexpr double MoveReferenceDistance = 125.0;

double OverviewDistance(pixie::FramebufferSize viewport) {
    if (viewport.width <= 0 || viewport.height <= 0) return 141.0;
    const auto aspect = static_cast<double>(viewport.width) / viewport.height;
    return 40.0 + 187.0 / std::min(aspect, 1.55);
}
}

Navigation::Navigation(std::optional<Box> overviewBounds, int topInset, int bottomInset)
    : overviewBounds_(overviewBounds), topInset_(topInset), bottomInset_(bottomInset) {}

pxVec3 Navigation::Direction() const {
    return {std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), std::cos(yaw_) * std::cos(pitch_)};
}

pxVec3 Navigation::EyePosition() const {
    return eye_.value_or(target_ + Direction() * distance_);
}

void Navigation::Reset() {
    target_ = pxVec3(0.0);
    eye_.reset();
    yaw_ = 0.11;
    pitch_ = 0.24;
    distance_ = 141.0;
    verticalFov_ = DefaultVerticalFov;
    overview_ = true;
}

void Navigation::Look(double horizontal, double vertical) {
    if (horizontal == 0.0 && vertical == 0.0) return;
    eye_ = EyePosition();
    Turn(horizontal, vertical);
    target_ = *eye_ - Direction() * distance_;
}

void Navigation::Orbit(double horizontal, double vertical) {
    if (horizontal == 0.0 && vertical == 0.0) return;
    eye_.reset();
    Turn(horizontal, vertical);
}

void Navigation::Turn(double horizontal, double vertical) {
    overview_ = false;
    yaw_ = std::remainder(yaw_ - horizontal * 0.006, 2.0 * std::numbers::pi);
    pitch_ = std::clamp(pitch_ + vertical * 0.006, -1.54, 1.54);
}

void Navigation::Zoom(double amount) {
    if (amount == 0.0) return;
    overview_ = false;
    const auto limit = std::max({680.0, distance_, 4.0 * OverviewDistance(camera_.Viewport())});
    const auto distance = std::clamp(distance_ * std::exp(-amount * 0.16), 0.45, limit);
    if (distance != distance_) eye_.reset();
    distance_ = distance;
}

void Navigation::AdjustVerticalFov(double notches) {
    if (std::isfinite(notches)) SetVerticalFov(verticalFov_ - DegreesPerNotch * notches);
}

void Navigation::ResetVerticalFov() {
    SetVerticalFov(DefaultVerticalFov);
}

void Navigation::SetVerticalFov(double degrees) {
    const auto adjusted = std::clamp(degrees, MinVerticalFov, MaxVerticalFov);
    if (adjusted == verticalFov_) return;
    verticalFov_ = adjusted;
    // Keep the fitted overview's current pose when changing its lens.
    overview_ = false;
}

void Navigation::Pan(double horizontal, double vertical) {
    const auto height = camera_.Viewport().height;
    if (height <= 0) return;
    const auto halfFovRadians = verticalFov_ * std::numbers::pi / 360.0;
    const auto scale = 2.0 * MoveReferenceDistance * std::tan(halfFovRadians) / height;
    Move({-horizontal * scale, vertical * scale, 0.0});
}

void Navigation::Move(pxVec3 local) {
    if (local == pxVec3(0.0)) return;
    overview_ = false;
    const auto forward = -Direction();
    const auto right = glm::normalize(glm::cross(forward, pxVec3(0.0, 1.0, 0.0)));
    const auto up = glm::cross(right, forward);
    const auto delta = (right * local.x + up * local.y + forward * local.z) * (distance_ / MoveReferenceDistance);
    target_ += delta;
    if (eye_) *eye_ += delta;
}

pxVec3 Navigation::DragOffset(pxVec3 anchor, pxVec2 pixels, bool depth) const {
    const auto height = camera_.Viewport().height;
    if (height <= 0) return pxVec3(0.0);
    const auto forward = -Direction();
    const auto distance = std::max(0.01, glm::dot(anchor - camera_.Position(), forward));
    const auto units = 2.0 * distance * std::tan(verticalFov_ * std::numbers::pi / 360.0) / height;
    if (depth) return forward * (-pixels.y * units);
    const auto right = glm::normalize(glm::cross(forward, pxVec3(0.0, 1.0, 0.0)));
    return (right * pixels.x - glm::cross(right, forward) * pixels.y) * units;
}

void Navigation::Focus(const Placement& placement) {
    overview_ = false;
    eye_.reset();
    target_ = placement.position;
    const auto span = placement.volume.Extent();
    distance_ = std::clamp(1.7 * std::max({span.x, span.y, span.z}), 2.0, 170.0);
    const auto viewport = camera_.Viewport();
    if (viewport.width > 0 && viewport.height > 0) {
        if (placement.cluster.radius > 0.0) FitBounds(placement.cluster.Bounds(), viewport, 2.0);
        else if (verticalFov_ != DefaultVerticalFov) FitBounds(placement.volume, viewport, 2.0);
    }
}

void Navigation::Restore(const CameraPose& pose) {
    target_ = pose.target;
    eye_ = pose.eye;
    yaw_ = pose.yaw;
    pitch_ = pose.pitch;
    distance_ = pose.distance;
    // The lens belongs to the session, while history restores the saved pose.
    overview_ = pose.overview && verticalFov_ == DefaultVerticalFov;
}

void Navigation::FitOverview(pixie::FramebufferSize viewport) {
    distance_ = OverviewDistance(viewport);
    if (!overviewBounds_ || viewport.width <= 0 || viewport.height <= 0) return;
    FitBounds(*overviewBounds_, viewport, 0.45);
}

void Navigation::FitBounds(const Box& bounds, pixie::FramebufferSize viewport, double minimumDistance) {
    const auto center = bounds.Center();
    const auto direction = Direction();
    const auto right = glm::normalize(glm::cross(pxVec3(0.0, 1.0, 0.0), direction));
    const auto up = glm::cross(direction, right);
    const auto half = bounds.Extent() * 0.5;
    const auto tangent = std::tan(verticalFov_ * std::numbers::pi / 360.0);
    const auto horizontal = 0.94 * tangent * viewport.width / viewport.height;
    const auto top = 1.0 - 2.0 * topInset_ / viewport.height;
    const auto bottom = -1.0 + 2.0 * bottomInset_ / viewport.height;
    const auto middle = (top + bottom) * 0.5;
    const auto vertical = std::max(0.01, (top - middle) * tangent);
    distance_ = minimumDistance;
    // Fit each corner in perspective. Shift the camera target so the
    // overview uses the space between the header and footer.
    for (int corner = 0; corner < 8; ++corner) {
        const pxVec3 point{corner & 1 ? half.x : -half.x, corner & 2 ? half.y : -half.y,
                           corner & 4 ? half.z : -half.z};
        const auto depth = glm::dot(direction, point);
        const auto x = glm::dot(right, point), y = glm::dot(up, point);
        distance_ = std::max({distance_, depth + 1.0, depth + std::abs(x) / horizontal,
            (y + top * tangent * depth) / vertical, (-y - bottom * tangent * depth) / vertical});
    }
    target_ = center - up * (middle * tangent * distance_);
}

void Navigation::Update(pixie::FramebufferSize viewport) {
    if (overview_) FitOverview(viewport);
    camera_.SetViewport(viewport);
    camera_.SetPerspective(verticalFov_, std::max(0.015, distance_ * 0.001),
                           std::max(1600.0, distance_ + 360.0));
    camera_.LookAt(EyePosition(), target_);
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
