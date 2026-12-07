#include "ClusterLayout.hpp"

#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <ranges>
#include <stdexcept>

namespace explorer {
namespace {
using Json = nlohmann::json;
constexpr auto Schema = "catgirl.cluster-layout/1";
constexpr double MinScale = 0.05, MaxScale = 8.0;
constexpr double CenterLimit = 4096.0, WorldLimit = 8192.0;
// More than the maximum accumulated error when converting two positions
// in the editable workspace and their radii to GPU floats.
constexpr double Gap = 0.01, Margin = 0.000001;
constexpr auto MaxBytes = 1024 * 1024;

bool Finite(pxVec3 value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

double CenterBound(double radius) { return std::min(CenterLimit, WorldLimit - radius); }

bool Inside(pxVec3 center, double radius) {
    const auto limit = CenterBound(radius);
    return limit >= 0.0 && Finite(center) && glm::all(glm::lessThanEqual(glm::abs(center), pxVec3(limit)));
}

bool Ready(pxVec3 center, double radius, std::span<const ClusterSphere> obstacles) {
    return Inside(center, radius) && std::ranges::none_of(obstacles, [&](const ClusterSphere& obstacle) {
        return glm::length(center - obstacle.center) + Margin < radius + obstacle.radius + Gap;
    });
}

// Distance interval along a unit ray within an inflated obstacle.
std::optional<std::pair<double, double>> Contact(pxVec3 center, pxVec3 direction,
                                                  double radius, const ClusterSphere& obstacle) {
    const auto offset = obstacle.center - center;
    const auto along = glm::dot(offset, direction);
    const auto normal = offset - along * direction;
    const auto reach = radius + obstacle.radius + Gap;
    const auto square = reach * reach - glm::dot(normal, normal);
    if (square <= 0.0) return std::nullopt;
    const auto half = std::sqrt(square);
    return std::pair{along - half, along + half};
}

std::optional<pxVec3> FreeCenter(pxVec3 requested, double radius, std::span<const ClusterSphere> obstacles) {
    const auto bound = CenterBound(radius);
    if (bound < 0.0) return std::nullopt;
    const auto start = glm::clamp(requested, pxVec3(-bound), pxVec3(bound));
    if (Ready(start, radius, obstacles)) return start;
    std::optional<pxVec3> best;
    double bestDistance = std::numeric_limits<double>::infinity();
    const auto tryDirection = [&](pxVec3 delta) {
        const auto length = glm::length(delta);
        if (length <= Margin) return;
        const auto direction = delta / length;
        std::vector<std::pair<double, double>> blocked;
        for (const auto& obstacle : obstacles) {
            const auto interval = Contact(start, direction, radius, obstacle);
            if (interval && interval->second > 0.0) blocked.push_back(*interval);
        }
        std::ranges::sort(blocked);
        double travel = 0.0;
        for (const auto& [first, last] : blocked) {
            if (first > travel) break;
            travel = std::max(travel, last + Margin);
        }
        const auto candidate = start + travel * direction;
        const auto distance = glm::length(candidate - requested);
        if (distance < bestDistance && Ready(candidate, radius, obstacles)) {
            best = candidate;
            bestDistance = distance;
        }
    };
    for (const auto& obstacle : obstacles) tryDirection(start - obstacle.center);
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z) tryDirection({x, y, z});
    return best;
}

std::optional<std::string> ReadFile(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return std::nullopt;
    if (std::filesystem::file_size(path) > MaxBytes) throw std::runtime_error("Cluster layout file is too large");
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot open cluster layout file");
    std::string bytes(std::istreambuf_iterator<char>(stream), {});
    if (stream.bad() || bytes.size() > MaxBytes) throw std::runtime_error("Cannot read cluster layout file");
    return bytes;
}

class FileLock {
public:
    explicit FileLock(const std::filesystem::path& path)
        : handle_(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle_ == INVALID_HANDLE_VALUE) throw std::runtime_error("Another Explorer is saving the cluster layout");
    }
    ~FileLock() { CloseHandle(handle_); }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
private:
    HANDLE handle_;
};
}  // namespace

ClusterLayout::ClusterLayout(const Graph& graph, std::vector<Placement>& placements, std::filesystem::path path)
    : graph_(graph), placements_(placements), automatic_(placements), largestMarker_(placements.size()), path_(std::move(path)) {
    for (const auto source : graph_.At(graph_.root).children) {
        auto& group = groups_.emplace(source, Group{{source}, {}, {automatic_[source].cluster.center, 1.0}}).first->second;
        for (std::size_t i = 0; i < group.vertices.size(); ++i) {
            const auto& children = graph_.At(group.vertices[i]).children;
            group.vertices.insert(group.vertices.end(), children.begin(), children.end());
        }
        for (const auto vertex : std::views::reverse(group.vertices)) {
            largestMarker_[vertex] = std::max(largestMarker_[vertex], automatic_[vertex].radius);
            if (vertex != source) {
                auto& parent = largestMarker_[*graph_.At(vertex).parent];
                parent = std::max(parent, largestMarker_[vertex]);
            }
        }
    }
    if (!path_.empty()) Open();
}

double ClusterLayout::MinimumScale(Group& group) {
    if (group.floor) return *group.floor;
    auto sorted = group.vertices;
    std::ranges::sort(sorted, [&](Vertex a, Vertex b) {
        return automatic_[a].position.x < automatic_[b].position.x;
    });
    const auto largest = largestMarker_[group.vertices.front()];
    double floor = MinScale;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        const auto& a = automatic_[sorted[i]];
        for (std::size_t j = i + 1; j < sorted.size(); ++j) {
            const auto& b = automatic_[sorted[j]];
            const auto difference = b.position - a.position;
            if (difference.x * floor >= a.radius + largest + Gap + Margin) break;
            const auto required = a.radius + b.radius + Gap + Margin;
            const auto square = glm::dot(difference, difference);
            if (square * floor * floor < required * required) floor = required / std::sqrt(square);
        }
    }
    return *(group.floor = floor);
}

double ClusterLayout::Radius(Vertex source, double scale) const {
    return scale * automatic_[source].cluster.radius + std::max(0.0, 1.0 - scale) * largestMarker_[source];
}

std::vector<ClusterSphere> ClusterLayout::Obstacles(Vertex source) const {
    const auto& root = automatic_[graph_.root];
    std::vector<ClusterSphere> obstacles{{root.position, root.radius}};
    for (const auto& [other, group] : groups_)
        if (other != source) obstacles.push_back(placements_[other].cluster);
    return obstacles;
}

bool ClusterLayout::HasOverride(Vertex source) const {
    return groups_.contains(source) && preferences_.contains(graph_.At(source).id);
}

bool ClusterLayout::HasPresentOverrides() const {
    return std::ranges::any_of(groups_, [&](const auto& entry) { return HasOverride(entry.first); });
}

void ClusterLayout::Place(Vertex source, Preference preference) {
    auto& group = groups_.at(source);
    group.current = preference;
    const auto original = automatic_[source].cluster.center;
    for (const auto vertex : group.vertices) {
        auto& place = placements_[vertex];
        place = automatic_[vertex];
        if (preference == Preference{original, 1.0}) continue;
        place.position = preference.center + (place.position - original) * preference.scale;
        place.cluster = {preference.center + (place.cluster.center - original) * preference.scale,
                         Radius(vertex, preference.scale)};
        place.volume = place.cluster.Bounds();
    }
}

void ClusterLayout::UpdateRoot() {
    auto& root = placements_[graph_.root];
    root = automatic_[graph_.root];
    const auto changed = std::ranges::any_of(groups_, [&](const auto& entry) {
        return entry.second.current != Preference{automatic_[entry.first].cluster.center, 1.0};
    });
    if (!changed) return;
    root.cluster = {root.position, root.radius};
    root.volume = root.cluster.Bounds();
    for (const auto& [source, group] : groups_) {
        const auto& sphere = placements_[source].cluster;
        const auto bounds = sphere.Bounds();
        root.volume.low = glm::min(root.volume.low, bounds.low);
        root.volume.high = glm::max(root.volume.high, bounds.high);
        root.cluster.radius = std::max(root.cluster.radius, glm::length(sphere.center - root.position) + sphere.radius);
    }
}

bool ClusterLayout::Translate(Vertex source, pxVec3 delta) {
    auto next = groups_.at(source).current;
    const auto radius = Radius(source, next.scale);
    const auto bound = CenterBound(radius);
    if (!Finite(delta) || bound < 0.0) return false;
    const auto goal = glm::clamp(next.center + delta, pxVec3(-bound), pxVec3(bound));
    const auto offset = goal - next.center;
    auto travel = glm::length(offset);
    if (travel <= Margin) return false;
    const auto direction = offset / travel;
    const auto obstacles = Obstacles(source);
    for (const auto& obstacle : obstacles) {
        const auto interval = Contact(next.center, direction, radius, obstacle);
        if (interval && interval->second > Margin)
            travel = std::min(travel, std::max(0.0, interval->first - Margin));
    }
    next.center += travel * direction;
    if (travel <= Margin || !Ready(next.center, radius, obstacles)) return false;
    return Edit(source, next);
}

bool ClusterLayout::ScaleBy(Vertex source, double multiplier) {
    auto& group = groups_.at(source);
    auto next = group.current;
    const auto obstacles = Obstacles(source);
    auto limit = WorldLimit - std::max({std::abs(next.center.x), std::abs(next.center.y), std::abs(next.center.z)});
    for (const auto& obstacle : obstacles)
        limit = std::min(limit, glm::length(next.center - obstacle.center) - obstacle.radius - Gap);
    const auto radius = automatic_[source].cluster.radius;
    const auto marker = largestMarker_[source];
    if (!(multiplier > 0.0) || limit < marker) return false;
    const auto ceiling = std::min(MaxScale, limit >= radius ? limit / radius : (limit - marker) / (radius - marker));
    const auto floor = MinimumScale(group);
    if (ceiling < floor) return false;
    next.scale = std::clamp(next.scale * multiplier, floor, ceiling);
    if (!Ready(next.center, Radius(source, next.scale), obstacles)) return false;
    return Edit(source, next);
}

bool ClusterLayout::Edit(Vertex source, Preference preference) {
    if (preference == groups_.at(source).current) return false;
    notice_.clear();
    preferences_.insert_or_assign(graph_.At(source).id, preference);
    Place(source, preference);
    UpdateRoot();
    dirty_ = true;
    return true;
}

bool ClusterLayout::Reset(Vertex source) {
    if (!HasOverride(source)) return false;
    const auto& original = automatic_[source].cluster;
    if (!Ready(original.center, original.radius, Obstacles(source))) {
        notice_ = "Automatic placement is blocked by another cluster";
        return false;
    }
    preferences_.erase(graph_.At(source).id);
    Place(source, {original.center, 1.0});
    UpdateRoot();
    dirty_ = true;
    notice_.clear();
    return true;
}

std::vector<Vertex> ClusterLayout::ResetPresent() {
    std::vector<Vertex> reset;
    for (const auto& [source, group] : groups_) {
        if (!preferences_.erase(graph_.At(source).id)) continue;
        Place(source, {automatic_[source].cluster.center, 1.0});
        reset.push_back(source);
    }
    if (!reset.empty()) {
        UpdateRoot();
        dirty_ = true;
        notice_.clear();
    }
    return reset;
}

void ClusterLayout::Open() {
    try {
        disk_ = ReadFile(path_);
        if (!disk_) return;
        const auto document = Json::parse(*disk_);
        const auto& clusters = document.at("clusters");
        if (document.at("schema") != Schema || !clusters.is_object()) throw std::runtime_error("Invalid cluster layout schema");
        for (const auto& [id, entry] : clusters.items()) {
            const auto& center = entry.at("center");
            if (!center.is_array() || center.size() != 3 || id.empty()) throw std::runtime_error("Invalid cluster center");
            const Preference preference{{center[0].get<double>(), center[1].get<double>(), center[2].get<double>()},
                                        entry.at("scale").get<double>()};
            if (!Inside(preference.center, 0.0) || !std::isfinite(preference.scale) ||
                preference.scale < MinScale || preference.scale > MaxScale) throw std::runtime_error("Invalid cluster preference");
            preferences_.emplace(id, preference);
        }
    } catch (const std::exception&) {
        preferences_.clear();
        writable_ = false;
        notice_ = "Cluster layout file could not be loaded. Edits apply for this session.";
        return;
    }

    const auto& root = automatic_[graph_.root];
    std::vector<ClusterSphere> occupied{{root.position, root.radius}};
    for (const auto& [source, group] : groups_)
        if (!HasOverride(source)) occupied.push_back(automatic_[source].cluster);
    auto resolved = preferences_;
    for (auto& [id, preference] : resolved) {
        const auto node = graph_.ids.find(id);
        if (node == graph_.ids.end() || !groups_.contains(node->second)) continue;
        const auto source = node->second;
        preference.scale = std::max(preference.scale, MinimumScale(groups_.at(source)));
        const auto radius = Radius(source, preference.scale);
        const auto position = FreeCenter(preference.center, radius, occupied);
        if (!position || preference.scale > MaxScale) {
            writable_ = false;
            notice_ = "Saved placement exceeds the editable space. Using automatic placement for this session.";
            preferences_.clear();
            return;
        }
        preference.center = *position;
        occupied.push_back({*position, radius});
    }
    dirty_ = preferences_ != resolved;
    preferences_ = std::move(resolved);
    for (const auto& [source, group] : groups_)
        if (HasOverride(source)) Place(source, preferences_.at(graph_.At(source).id));
    UpdateRoot();
    Save();
}

void ClusterLayout::Save() {
    if (path_.empty() || !dirty_) return;
    if (!writable_) {
        notice_ = "Cluster layout file is unavailable. Edits apply for this session.";
        return;
    }
    auto staged = path_;
    staged += "." + std::to_string(GetCurrentProcessId()) + "." +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pending";
    try {
        Json clusters = Json::object();
        for (const auto& [id, preference] : preferences_) {
            const auto [x, y, z] = std::array{preference.center.x, preference.center.y, preference.center.z};
            clusters[id] = {{"center", {x, y, z}}, {"scale", preference.scale}};
        }
        const auto bytes = Json{{"schema", Schema}, {"clusters", std::move(clusters)}}.dump() + '\n';
        if (bytes.size() > MaxBytes) throw std::runtime_error("Cluster layout file is too large");
        std::filesystem::create_directories(std::filesystem::absolute(path_).parent_path());
        auto lock = path_;
        lock += ".lock";
        const FileLock writer(lock);
        if (ReadFile(path_) != disk_) throw std::runtime_error("Cluster layout changed on disk");
        {
            std::ofstream stream(staged, std::ios::binary);
            stream << bytes;
            stream.close();
            if (!stream) throw std::runtime_error("Cannot stage cluster layout");
        }
        if (!MoveFileExW(staged.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot publish cluster layout");
        disk_ = bytes;
        dirty_ = false;
    } catch (const std::exception&) {
        std::error_code ignored;
        std::filesystem::remove(staged, ignored);
        notice_ = "Cluster layout could not be saved. Edits apply for this session.";
    }
}
}  // namespace explorer
