#include "Revision.hpp"

#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <limits>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>

namespace explorer {
namespace {
using Json = nlohmann::json;

std::string Fingerprint(const Graph& graph, const Node& node, const Dimension* axis) {
    std::uint64_t hash = 14695981039346656037ULL;
    const auto append = [&](std::string_view bytes) {
        // The length delimiter separates adjacent fields without losing embedded NULs.
        for (const auto byte : bytes) hash = (hash ^ static_cast<unsigned char>(byte)) * 1099511628211ULL;
        hash = (hash ^ bytes.size()) * 1099511628211ULL;
    };
    append(node.kind); append(node.label); append(node.source); append(node.type);
    append(node.group); append(node.sourceId); append(node.value);
    std::vector<std::string_view> children;
    for (const auto child : node.children) children.push_back(graph.At(child).id);
    std::ranges::sort(children);
    for (const auto id : children) append(id);
    if (axis) {
        append(axis->name);
        append(axis->multiple ? "multiple" : "single");
        append(axis->customEntries ? "custom" : "closed");
        children.clear();
        for (const auto child : axis->choices) children.push_back(graph.At(child).id);
        std::ranges::sort(children);
        for (const auto id : children) append(id);
    }
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << hash;
    return out.str();
}

std::optional<std::string> ReadExisting(const std::filesystem::path& path) {
    if (path.empty() || !std::filesystem::exists(path)) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open catalog revision state");
    return std::string(std::istreambuf_iterator<char>(input), {});
}

class RevisionLock {
public:
    explicit RevisionLock(const std::filesystem::path& path)
        : handle_(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle_ == INVALID_HANDLE_VALUE) throw std::runtime_error("Catalog revision state is in use by another writer");
    }
    ~RevisionLock() { CloseHandle(handle_); }
    RevisionLock(const RevisionLock&) = delete;
    RevisionLock& operator=(const RevisionLock&) = delete;
private:
    HANDLE handle_;
};

std::size_t NextSlot(const std::map<std::string, std::size_t>& slots) {
    std::set<std::size_t> used;
    for (const auto& [id, index] : slots) {
        if (index == std::numeric_limits<std::size_t>::max() || !used.insert(index).second) throw std::runtime_error("Invalid layout slot ledger");
    }
    return used.empty() ? 0 : *used.rbegin() + 1;
}
}

RevisionState RevisionState::Open(const std::filesystem::path& path) {
    RevisionState state;
    state.path_ = path;
    state.diskBytes_ = ReadExisting(path);
    if (!state.diskBytes_) return state;
    const auto doc = Json::parse(*state.diskBytes_);
    if (doc.at("schema") != "catgirl.catalog-state/1") throw std::runtime_error("Unsupported catalog revision state");
    state.digest_ = doc.at("datasetSha256");
    state.regions_ = doc.at("regions");
    state.nextRegion_ = NextSlot(state.regions_);
    state.anchors_ = doc.at("anchors");
    for (const auto& [region, slots] : state.anchors_) state.anchorNext_[region] = NextSlot(slots);
    for (const auto& row : doc.at("entities").items()) {
        const auto& value = row.value();
        Entity entity{value.at("fingerprint"), value.at("classification"), {}, value.at("present")};
        if (value.contains("position")) {
            const auto point = value.at("position").get<std::array<double, 3>>();
            entity.position = pxVec3(point[0], point[1], point[2]);
            if (!pixie::IsFinite3D(*entity.position)) throw std::runtime_error("Non-finite retained position");
        }
        state.entities_.emplace(row.key(), std::move(entity));
    }
    const auto& changes = doc.at("changes");
    state.changes_ = {changes.at("previousDigest"), changes.at("added"), changes.at("removed"),
                      changes.at("modified"), changes.at("reinserted")};
    return state;
}

const RevisionChanges& RevisionState::Compare(const Graph& graph, std::string_view digest) {
    if (digest == digest_) return changes_;
    changes_ = {};
    changes_.previousDigest = digest_;
    std::unordered_map<Vertex, const Dimension*> axes;
    for (const auto& axis : graph.dimensions) axes.emplace(axis.axis, &axis);
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        const auto& node = graph.At(vertex);
        const auto axis = axes.find(vertex);
        const auto fingerprint = Fingerprint(graph, node, axis == axes.end() ? nullptr : axis->second);
        const auto [old, created] = entities_.try_emplace(node.id);
        if (created) changes_.added.push_back(node.id);
        else if (!old->second.present) changes_.reinserted.push_back(node.id);
        else if (old->second.fingerprint != fingerprint) changes_.modified.push_back(node.id);
        old->second.fingerprint = fingerprint;
        old->second.present = true;
    }
    for (auto& [id, entity] : entities_) {
        if (entity.present && !graph.ids.contains(id)) {
            entity.present = false;
            changes_.removed.push_back(id);
        }
    }
    for (auto* group : {&changes_.added, &changes_.removed, &changes_.modified, &changes_.reinserted}) {
        std::ranges::sort(*group);
    }
    digest_ = digest;
    dirty_ = true;
    return changes_;
}

std::size_t RevisionState::RegionSlot(const std::string& id) {
    const auto [entry, inserted] = regions_.try_emplace(id, nextRegion_);
    if (inserted) { ++nextRegion_; dirty_ = true; }
    return entry->second;
}

std::size_t RevisionState::AnchorSlot(const std::string& region, const std::string& id) {
    auto& next = anchorNext_[region];
    const auto [entry, inserted] = anchors_[region].try_emplace(id, next);
    if (inserted) { ++next; dirty_ = true; }
    return entry->second;
}

pxVec3 RevisionState::Preserve(const std::string& id, const std::string& classification, pxVec3 proposed) {
    auto& entity = entities_.at(id);
    if (entity.position && entity.classification == classification) return *entity.position;
    entity.position = proposed;
    entity.classification = classification;
    dirty_ = true;
    return proposed;
}

void RevisionState::Save() const {
    if (path_.empty() || !dirty_) return;
    std::filesystem::create_directories(std::filesystem::absolute(path_).parent_path());
    auto lockPath = path_;
    lockPath += ".lock";
    const RevisionLock writer(lockPath);
    if (ReadExisting(path_) != diskBytes_) throw std::runtime_error("Catalog revision state changed. Reopen against the current ledger");
    const auto& delta = changes_;
    Json doc{{"schema", "catgirl.catalog-state/1"}, {"datasetSha256", digest_}, {"regions", regions_}, {"anchors", anchors_},
             {"changes", {{"previousDigest", delta.previousDigest}, {"added", delta.added}, {"removed", delta.removed},
                          {"modified", delta.modified}, {"reinserted", delta.reinserted}}}, {"entities", Json::object()}};
    for (const auto& [id, entity] : entities_) {
        Json row{{"fingerprint", entity.fingerprint}, {"classification", entity.classification}, {"present", entity.present}};
        if (entity.position) row["position"] = {entity.position->x, entity.position->y, entity.position->z};
        doc["entities"][id] = std::move(row);
    }
    auto stage = path_;
    stage += "." + std::to_string(GetCurrentProcessId()) + "." +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pending";
    {
        std::ofstream stream(stage, std::ios::binary);
        stream << doc.dump() << '\n';
        stream.flush();
        if (!stream) throw std::runtime_error("Cannot write catalog revision state");
    }
    if (!MoveFileExW(stage.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw std::runtime_error("Cannot publish catalog revision state. Staged state: " + stage.string());
    }
}
}  // namespace explorer
