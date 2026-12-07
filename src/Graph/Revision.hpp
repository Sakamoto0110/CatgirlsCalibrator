#pragma once

#include "Layout.hpp"

#include <map>

namespace explorer {
struct RevisionChanges {
    std::string previousDigest;
    std::vector<std::string> added, removed, modified, reinserted;
};

class RevisionState {
public:
    static RevisionState Open(const std::filesystem::path& path);
    const RevisionChanges& Compare(const Graph& graph, std::string_view digest);
    std::size_t RegionSlot(const std::string& id);
    std::size_t AnchorSlot(const std::string& region, const std::string& id);
    pxVec3 Preserve(const std::string& id, const std::string& classification, pxVec3 proposed);
    void Save() const;

private:
    struct Entity {
        std::string fingerprint, classification;
        std::optional<pxVec3> position;
        bool present = false;
    };
    std::filesystem::path path_;
    std::map<std::string, Entity> entities_;
    std::map<std::string, std::size_t> regions_;
    std::map<std::string, std::map<std::string, std::size_t>> anchors_;
    std::map<std::string, std::size_t> anchorNext_;
    std::size_t nextRegion_ = 0;
    std::optional<std::string> diskBytes_;
    std::string digest_;
    RevisionChanges changes_;
    bool dirty_ = false;
};
}  // namespace explorer
