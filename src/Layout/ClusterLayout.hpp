#pragma once

#include "Layout.hpp"

#include <map>

namespace explorer {
// Edits only the connected presentation. The renderer retains the placement
// storage so scene caches and picking keep the same vertex indexing.
class ClusterLayout {
public:
    ClusterLayout(const Graph& graph, std::vector<Placement>& placements, std::filesystem::path path);

    bool HasOverride(Vertex source) const;
    bool HasPresentOverrides() const;
    bool Translate(Vertex source, pxVec3 delta);
    bool ScaleBy(Vertex source, double multiplier);
    bool Reset(Vertex source);
    std::vector<Vertex> ResetPresent();
    void Save();
    std::string_view Notice() const { return notice_; }

private:
    struct Preference {
        pxVec3 center;
        double scale;
        bool operator==(const Preference&) const = default;
    };

    struct Group {
        std::vector<Vertex> vertices;
        std::optional<double> floor;
        Preference current;
    };

    double MinimumScale(Group& group);
    double Radius(Vertex source, double scale) const;
    std::vector<ClusterSphere> Obstacles(Vertex source) const;
    bool Edit(Vertex source, Preference preference);
    void Place(Vertex source, Preference preference);
    void UpdateRoot();
    void Open();

    const Graph& graph_;
    std::vector<Placement>& placements_;
    const std::vector<Placement> automatic_;
    std::vector<double> largestMarker_;
    std::map<Vertex, Group> groups_;
    std::map<std::string, Preference> preferences_;
    std::filesystem::path path_;
    std::optional<std::string> disk_;
    std::string notice_;
    bool dirty_ = false, writable_ = true;
};
}  // namespace explorer
