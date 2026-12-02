#include "ManualLinks.hpp"

#include <nlohmann/json.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace explorer {
namespace {
using Json = nlohmann::json;
constexpr std::string_view Schema = "catgirl.manual-links/2";
constexpr std::string_view PriorSchema = "catgirl.manual-links/1";
constexpr std::array<std::string_view, 6> Types{
    "association", "compatible", "incompatible", "requires", "prefers", "similar"};

[[noreturn]] void WindowsError(const char* action) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), action);
}

class FileHandle {
public:
    explicit FileHandle(HANDLE handle) : handle_(handle) {}
    ~FileHandle() { if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    HANDLE Get() const { return handle_; }
private:
    HANDLE handle_;
};

std::string NewId() {
    std::array<UCHAR, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        throw std::runtime_error("Cannot generate a manual relation identity");
    }
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    std::string result;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
        result += std::format("{:02x}", static_cast<unsigned>(bytes[i]));
    }
    return result;
}

bool Hex(char value) { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); }

bool IsDigest(const std::string& value) { return value.size() == 64 && std::ranges::all_of(value, Hex); }

bool IsId(const std::string& value) {
    if (value.size() != 36) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? value[i] != '-' : !Hex(value[i])) return false;
    }
    return true;
}

std::string Now() {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", time.wYear, time.wMonth, time.wDay,
                       time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
}

bool DateValid(const std::string& value) {
    if (value.size() != 24 || value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
        value[13] != ':' || value[16] != ':' || value[19] != '.' || value[23] != 'Z') return false;
    const auto number = [&](std::size_t start, std::size_t count) {
        unsigned result = 0;
        const auto* first = value.data() + start;
        const auto last = first + count;
        const auto converted = std::from_chars(first, last, result);
        return converted.ec == std::errc{} && converted.ptr == last ? result : std::numeric_limits<unsigned>::max();
    };
    const auto year = number(0, 4);
    const auto month = number(5, 2);
    const auto day = number(8, 2);
    return year >= 1 && year <= 9999 && month <= 12 && day <= 31 &&
        (std::chrono::year(static_cast<int>(year)) / std::chrono::month(month) / std::chrono::day(day)).ok() &&
        number(11, 2) <= 23 && number(14, 2) <= 59 && number(17, 2) <= 59 && number(20, 3) <= 999;
}

void ValidateText(const std::string& value, std::size_t limit, bool required, const char* label) {
    if (!std::in_range<int>(value.size()) || value.size() > limit ||
        (required && value.find_first_not_of(" \t\r\n") == std::string::npos) ||
        std::ranges::any_of(value, [](unsigned char ch) { return ch < 0x20 || ch == 0x7f; }) ||
        (!value.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                              static_cast<int>(value.size()), nullptr, 0) == 0)) {
        throw std::invalid_argument(std::string("Invalid ") + label);
    }
}

void ValidateFields(const LinkFields& fields) {
    ValidateText(fields.from, std::numeric_limits<int>::max(), true, "origin endpoint");
    ValidateText(fields.to, std::numeric_limits<int>::max(), true, "destination endpoint");
    ValidateText(fields.title, 160, true, "title. Enter a title or description");
    ValidateText(fields.note, 640, false, "annotation");
    if (static_cast<std::size_t>(fields.kind) >= Types.size() ||
        (fields.intensity && (!std::isfinite(*fields.intensity) || *fields.intensity < 0 || *fields.intensity > 1))) {
        throw std::invalid_argument("Relation type or intensity is invalid");
    }
    if (fields.direction != LinkDirection::Directed && fields.direction != LinkDirection::Undirected) {
        throw std::invalid_argument("Invalid direction");
    }
}

std::optional<std::string> ReadExisting(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return std::nullopt;
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Overlay path must be a regular file");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > std::string{}.max_size()) throw std::runtime_error("Cannot read overlay file");
    std::string bytes(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Cannot read complete overlay file");
    }
    return bytes;
}

void WriteNew(const std::filesystem::path& path, const std::string& bytes) {
    const FileHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr));
    if (file.Get() == INVALID_HANDLE_VALUE) WindowsError("Create staged overlay");
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(file.Get(), bytes.data() + offset, chunk, &written, nullptr)) WindowsError("Write staged overlay");
        if (written != chunk) throw std::runtime_error("Short write of staged overlay");
        offset += written;
    }
    if (!FlushFileBuffers(file.Get())) WindowsError("Flush staged overlay");
}

std::vector<ManualLink> Decode(const Json& document) {
    const auto schema = document.at("schema").get<std::string>();
    const bool legacy = schema == PriorSchema;
    if (!document.is_object() || document.size() != 3 || (!legacy && schema != Schema) ||
        !document.at("links").is_array()) {
        throw std::runtime_error("Unsupported relation overlay schema");
    }
    std::unordered_set<std::string> ids;
    std::vector<ManualLink> rows;
    for (const auto& row : document.at("links")) {
        const auto baseSize = 10U + row.contains("note") + (!legacy && row.contains("intensity"));
        if (!row.is_object() || row.size() != baseSize || row.at("origin") != "manual") {
            throw std::runtime_error("Invalid authored relation record");
        }
        const auto type = row.at("type").get<std::string>();
        const auto kind = legacy && type == "manual-link" ? Types.begin() : std::ranges::find(Types, type);
        if ((legacy && type != "manual-link") || kind == Types.end()) throw std::runtime_error("Unknown relation type");
        const auto direction = row.at("direction").get<std::string>();
        if (direction != "directed" && direction != "undirected") throw std::runtime_error("Invalid relation direction");
        std::optional<double> intensity;
        if (!legacy && row.contains("intensity")) intensity = row.at("intensity").get<double>();
        ManualLink link{row.at("id"), row.at("createdAt"), row.at("updatedAt"), row.at("datasetSha256"),
                        {row.at("from"), row.at("to"), row.at(legacy ? "title" : "description"),
                         row.value("note", std::string{}), direction == "directed" ? LinkDirection::Directed : LinkDirection::Undirected,
                         static_cast<RelationKind>(kind - Types.begin()), intensity}};
        ValidateFields(link.fields);
        if (!IsId(link.id) || !ids.insert(link.id).second || !IsDigest(link.datasetSha256) ||
            !DateValid(link.createdAt) || !DateValid(link.updatedAt) || link.updatedAt < link.createdAt) {
            throw std::runtime_error("Invalid or duplicate relation identity, digest, or timestamp");
        }
        rows.push_back(std::move(link));
    }
    return rows;
}
}

std::string_view RelationName(RelationKind kind) {
    return Types.at(static_cast<std::size_t>(kind));
}

std::string_view DirectionName(LinkDirection direction) {
    return direction == LinkDirection::Directed ? "directed" : "undirected";
}

LinkOverlay LinkOverlay::Open(std::filesystem::path path, std::string datasetSha256, const Graph& graph) {
    LinkOverlay overlay;
    if (!IsDigest(datasetSha256)) throw std::invalid_argument("Invalid dataset digest");
    overlay.path_ = std::filesystem::absolute(path).lexically_normal();
    overlay.graph_ = &graph;
    overlay.currentDigest_ = datasetSha256;
    overlay.documentDigest_ = std::move(datasetSha256);
    try {
        overlay.diskBytes_ = ReadExisting(overlay.path_);
        if (overlay.diskBytes_) {
            std::vector<std::unordered_set<std::string>> keys;
            const auto checkKeys = [&keys](int, Json::parse_event_t event, Json& parsed) {
                if (event == Json::parse_event_t::object_start) keys.emplace_back();
                if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get<std::string>()).second) {
                    throw std::runtime_error("Repeated property in manual overlay");
                }
                if (event == Json::parse_event_t::object_end) keys.pop_back();
                return true;
            };
            const auto json = Json::parse(*overlay.diskBytes_, checkKeys);
            overlay.documentDigest_ = json.at("datasetSha256");
            if (!IsDigest(overlay.documentDigest_)) throw std::runtime_error("Invalid overlay dataset digest");
            overlay.links_ = Decode(json);
            overlay.saved_ = overlay.links_;
            for (const auto& link : overlay.links_) overlay.ids_.insert(link.id);
        }
    } catch (const std::exception& err) {
        overlay.error_ = std::string("Overlay is read-only: ") + err.what();
        overlay.writable_ = false;
    }
    overlay.RefreshRevision();
    return overlay;
}

void LinkOverlay::RefreshRevision() {
    differentRevision_ = documentDigest_ != currentDigest_ ||
        std::ranges::any_of(links_, [&](const ManualLink& link) { return link.datasetSha256 != currentDigest_; });
}

LinkEndpoints LinkOverlay::Resolve(const LinkFields& fields) const {
    const auto resolve = [&](const std::string& id) -> std::optional<Vertex> {
        const auto row = graph_->ids.find(id);
        return row == graph_->ids.end() ? std::nullopt : std::optional(row->second);
    };
    return {resolve(fields.from), resolve(fields.to)};
}

void LinkOverlay::Index() const {
    if (indexed_) return;
    adjacency_.clear();
    conflicts_.assign(links_.size(), false);
    unresolved_ = 0;
    using Range = std::array<unsigned, 2>;
    // For each ordered endpoint pair keep positive and negative assertions. Undirected
    // assertions participate in both orientations, without becoming a second record.
    std::unordered_map<Vertex, std::unordered_map<Vertex, Range>> assertions;
    for (std::size_t i = 0; i < links_.size(); ++i) {
        const auto& fields = links_[i].fields;
        const auto pair = Resolve(fields);
        if (pair.from) adjacency_[*pair.from].push_back(i);
        if (pair.to && pair.to != pair.from) adjacency_[*pair.to].push_back(i);
        if (!pair.from || !pair.to) {
            ++unresolved_;
            continue;
        }
        if (fields.kind != RelationKind::Compatible && fields.kind != RelationKind::Requires && fields.kind != RelationKind::Incompatible) continue;
        const auto side = fields.kind == RelationKind::Incompatible ? 1 : 0;
        assertions[*pair.from][*pair.to][side] = 1;
        if (fields.direction == LinkDirection::Undirected) assertions[*pair.to][*pair.from][side] = 1;
    }
    const auto opposite = [&](Vertex start, Vertex end, std::size_t side) {
        const auto source = assertions.find(start);
        if (source == assertions.end()) return false;
        const auto target = source->second.find(end);
        return target != source->second.end() && target->second[side] != 0;
    };
    for (std::size_t i = 0; i < links_.size(); ++i) {
        const auto& fields = links_[i].fields;
        if (fields.kind != RelationKind::Compatible && fields.kind != RelationKind::Requires && fields.kind != RelationKind::Incompatible) continue;
        const auto pair = Resolve(fields);
        if (!pair.from || !pair.to) continue;
        const auto side = fields.kind == RelationKind::Incompatible ? 0 : 1;
        conflicts_[i] = opposite(*pair.from, *pair.to, side) ||
            (fields.direction == LinkDirection::Undirected && opposite(*pair.to, *pair.from, side));
    }
    indexed_ = true;
}

std::size_t LinkOverlay::UnresolvedCount() const { Index(); return unresolved_; }

std::span<const std::size_t> LinkOverlay::Incident(Vertex vertex) const {
    Index();
    const auto found = adjacency_.find(vertex);
    return found == adjacency_.end() ? std::span<const std::size_t>{} : std::span<const std::size_t>(found->second);
}

bool LinkOverlay::Contradicted(std::size_t index) const { Index(); return conflicts_.at(index); }
std::size_t LinkOverlay::ContradictedCount() const { Index(); return std::ranges::count(conflicts_, true); }

const ManualLink* LinkOverlay::Find(std::string_view id) const {
    const auto position = std::ranges::find(links_, id, &ManualLink::id);
    return position == links_.end() ? nullptr : &*position;
}

void LinkOverlay::ValidateChange(const LinkFields& fields, const LinkFields* previous) const {
    if (!writable_) throw std::runtime_error(error_);
    ValidateFields(fields);
    const auto endpoints = Resolve(fields);
    if ((!endpoints.from && (!previous || previous->from != fields.from)) ||
        (!endpoints.to && (!previous || previous->to != fields.to))) {
        throw std::invalid_argument("Select an existing canonical vertex for each endpoint");
    }
}

std::string LinkOverlay::Create(LinkFields fields) {
    ValidateChange(fields, nullptr);
    auto id = NewId();
    while (ids_.contains(id)) id = NewId();
    ids_.insert(id);
    const auto time = Now();
    links_.push_back({id, time, time, currentDigest_, std::move(fields)});
    indexed_ = false;
    pending_ = true;
    return id;
}

void LinkOverlay::Edit(std::string_view id, LinkFields fields) {
    const auto match = std::ranges::find(links_, id, &ManualLink::id);
    if (match == links_.end()) throw std::out_of_range("Relation no longer exists");
    ValidateChange(fields, &match->fields);
    match->fields = std::move(fields);
    match->updatedAt = std::max(match->updatedAt, Now());
    indexed_ = false;
    pending_ = true;
}

void LinkOverlay::Remove(std::string_view id) {
    if (!writable_) throw std::runtime_error(error_);
    const auto link = std::ranges::find(links_, id, &ManualLink::id);
    if (link == links_.end()) throw std::out_of_range("Relation no longer exists");
    ids_.erase(link->id);
    links_.erase(link);
    indexed_ = false;
    pending_ = true;
    RefreshRevision();
}

std::string LinkOverlay::Serialize() const {
    Json rows = Json::array();
    for (const auto& link : links_) {
        const auto& fields = link.fields;
        Json row{{"id", link.id}, {"createdAt", link.createdAt}, {"updatedAt", link.updatedAt},
                 {"datasetSha256", link.datasetSha256}, {"origin", "manual"}, {"type", RelationName(fields.kind)},
                 {"direction", DirectionName(fields.direction)}, {"from", fields.from}, {"to", fields.to},
                 {"description", fields.title}};
        if (fields.intensity) row["intensity"] = *fields.intensity;
        if (!fields.note.empty()) row["note"] = fields.note;
        rows.push_back(std::move(row));
    }
    return Json{{"schema", Schema}, {"datasetSha256", documentDigest_}, {"links", std::move(rows)}}.dump(2) + "\n";
}

bool LinkOverlay::Save() {
    if (!writable_) return false;
    if (!pending_) return true;

    std::string bytes;
    std::filesystem::path staged;
    bool stageComplete = false;
    try {
        bytes = Serialize();
        // Allocate the post-commit memory before replacing the file.
        auto saved = links_;
        std::optional<std::string> disk(bytes);
        std::filesystem::create_directories(path_.parent_path());
        auto lockPath = path_;
        lockPath += L".lock";
        const FileHandle lock(CreateFileW(lockPath.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                         FILE_ATTRIBUTE_NORMAL, nullptr));
        if (lock.Get() == INVALID_HANDLE_VALUE) WindowsError("Lock overlay for saving");
        if (ReadExisting(path_) != diskBytes_) throw std::runtime_error("Overlay changed on disk. Review the recovery copy");
        staged = path_;
        staged += "." + NewId() + ".pending";
        WriteNew(staged, bytes);
        stageComplete = true;
        if (!MoveFileExW(staged.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            WindowsError("Replace overlay");
        }
        ClearRecovery();
        diskBytes_.swap(disk);
        saved_.swap(saved);
        pending_ = false;
        error_.clear();
        return true;
    } catch (const std::exception& err) {
        error_ = std::string("Save failed: ") + err.what();
        if (stageComplete) {
            ClearRecovery();
            recoveryPath_.swap(staged);
        } else {
            std::error_code ignored;
            if (!staged.empty()) std::filesystem::remove(staged, ignored);
            try {
                if (!bytes.empty()) {
                    auto fallback = std::filesystem::temp_directory_path() /
                        ("CatGirlGraphExplorer-recovery-" + NewId() + ".json");
                    WriteNew(fallback, bytes);
                    ClearRecovery();
                    recoveryPath_.swap(fallback);
                }
            } catch (const std::exception&) {
                error_ += ". Changes remain available in this session";
            }
        }
        return false;
    }
}

void LinkOverlay::ClearRecovery() {
    if (recoveryPath_.empty()) return;
    std::error_code ignored;
    std::filesystem::remove(recoveryPath_, ignored);
    recoveryPath_.clear();
}

void LinkOverlay::DiscardPending() {
    if (!pending_) return;
    links_ = saved_;
    ids_.clear();
    for (const auto& link : links_) ids_.insert(link.id);
    indexed_ = false;
    pending_ = false;
    error_.clear();
    ClearRecovery();
    RefreshRevision();
}
}  // namespace explorer
