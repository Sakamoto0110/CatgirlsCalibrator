#pragma once

#include "Graph.hpp"

#include <span>
#include <string_view>
#include <unordered_set>

namespace explorer {
enum class LinkDirection { Directed, Undirected };
enum class RelationKind { Association, Compatible, Incompatible, Requires, Prefers, Similar, Count };
std::string_view RelationName(RelationKind kind);
std::string_view DirectionName(LinkDirection direction);

struct LinkFields {
    std::string from, to, title, note;
    LinkDirection direction = LinkDirection::Directed;
    RelationKind kind = RelationKind::Association;
    std::optional<double> intensity;
};

struct ManualLink {
    std::string id, createdAt, updatedAt, datasetSha256;
    LinkFields fields;
};

struct LinkEndpoints {
    std::optional<Vertex> from, to;
};

class LinkOverlay {
public:
    static LinkOverlay Open(std::filesystem::path path, std::string datasetSha256, const Graph& graph);
    std::string Create(LinkFields fields);
    void Edit(std::string_view id, LinkFields fields);
    void Remove(std::string_view id);
    bool Save();
    void DiscardPending();
    LinkEndpoints Resolve(const LinkFields& fields) const;
    const ManualLink* Find(std::string_view id) const;
    const std::vector<ManualLink>& Links() const { return links_; }
    const std::string& Error() const { return error_; }
    const std::filesystem::path& Path() const { return path_; }
    const std::filesystem::path& RecoveryPath() const { return recoveryPath_; }
    bool Writable() const { return writable_; }
    bool Pending() const { return pending_; }
    bool DifferentRevision() const { return differentRevision_; }
    std::size_t UnresolvedCount() const;
    std::span<const std::size_t> Incident(Vertex vertex) const;
    bool Contradicted(std::size_t index) const;
    std::size_t ContradictedCount() const;

private:
    std::string Serialize() const;
    void RefreshRevision();
    void ValidateChange(const LinkFields& fields, const LinkFields* previous) const;
    void ClearRecovery();
    void Index() const;

    mutable std::unordered_map<Vertex, std::vector<std::size_t>> adjacency_;
    mutable std::vector<bool> conflicts_;
    mutable std::size_t unresolved_ = 0;
    mutable bool indexed_ = false;
    std::unordered_set<std::string> ids_;
    const Graph* graph_ = nullptr;
    std::filesystem::path path_, recoveryPath_;
    std::string currentDigest_, documentDigest_, error_;
    std::optional<std::string> diskBytes_;
    std::vector<ManualLink> links_, saved_;
    bool writable_ = true, pending_ = false, differentRevision_ = false;
};
}  // namespace explorer
