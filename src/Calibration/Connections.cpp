#include "Connections.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <system_error>

namespace explorer {
namespace {
using Json = EngineJson;
constexpr std::array<std::string_view, 4> Directions{"outgoing", "incoming", "undirected", "all"};
constexpr std::array<std::string_view, 4> Scopes{"", "actor", "actor-scene", "scene"};
constexpr std::size_t MaxDocumentBytes = 16 * 1024 * 1024;

struct StalePreferenceRevision : std::runtime_error {
    StalePreferenceRevision() : std::runtime_error("Preference revision changed on disk. Reload before saving.") {}
};

struct File {
    HANDLE handle;
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

[[noreturn]] void FileError(const char* operation) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
}

std::string ReadBounded(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path) || std::filesystem::file_size(path) > MaxDocumentBytes)
        throw std::runtime_error("Expected a regular connection document of at most 16 MiB");
    return ReadEngineInput(path);
}

std::optional<std::string> ReadSaved(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return std::nullopt;
    return ReadBounded(path);
}

std::string NextRevision() {
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Cannot generate the next preference revision");
    std::string result = "explorer-";
    for (const auto byte : bytes) result += std::format("{:02x}", byte);
    return result;
}

void ReplaceSaved(const std::filesystem::path& path, const std::optional<std::string>& expected,
                  const std::string& body, const std::string& revision) {
    std::filesystem::create_directories(path.parent_path());
    auto lockPath = path;
    lockPath += L".lock";
    const File lock{CreateFileW(lockPath.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (lock.handle == INVALID_HANDLE_VALUE) FileError("Lock preference file");
    if (ReadSaved(path) != expected) throw StalePreferenceRevision{};
    auto stage = path;
    stage += "." + revision + ".pending";
    bool created = false;
    try {
        {
            const File file{CreateFileW(stage.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr)};
            if (file.handle == INVALID_HANDLE_VALUE) FileError("Create staged preference file");
            created = true;
            DWORD written = 0;
            if (!WriteFile(file.handle, body.data(), static_cast<DWORD>(body.size()), &written, nullptr))
                FileError("Write staged preference file");
            if (written != body.size()) throw std::runtime_error("Incomplete preference file write");
            if (!FlushFileBuffers(file.handle)) FileError("Flush staged preference file");
        }
        if (!MoveFileExW(stage.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            FileError("Replace preference file");
    } catch (...) {
        if (created) {
            std::error_code ignored;
            std::filesystem::remove(stage, ignored);
        }
        throw;
    }
}

bool Ok(const Json& outcome) { return outcome.at("status") == "ok"; }

std::string StatusText(const Json& result) {
    auto status = result.at("status").get<std::string>();
    for (const auto& reason : result.at("reasons"))
        status += " / " + reason.at("code").get<std::string>();
    return status;
}

Json RevisionOf(const Json& document) {
    return document.is_null() ? Json{} : document.at("revision");
}

std::optional<double> ReadWeight(std::string_view text) {
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) return std::nullopt;
    }
    if (text.empty()) return std::nullopt;
    double value = 0.0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        !std::isfinite(value) || value < -1.0 || value > 1.0) return std::nullopt;
    return value;
}

void AppendText(std::string& value, std::u32string_view text, std::size_t limit) {
    for (const auto code : text) {
        if (code < 32 || code == 127 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) continue;
        const auto scalar = code <= 0xffff ? std::array{static_cast<wchar_t>(code), L'\0'} :
            std::array{static_cast<wchar_t>(0xd800 + ((code - 0x10000) >> 10)),
                       static_cast<wchar_t>(0xdc00 + ((code - 0x10000) & 0x3ff))};
        std::array<char, 4> utf8{};
        const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, scalar.data(),
            code <= 0xffff ? 1 : 2, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
        if (size > 0 && value.size() + size <= limit) value.append(utf8.data(), size);
    }
}
}  // namespace

Connections::Connections(const EngineCatalog& catalog, const Graph& graph, const std::filesystem::path& draftPath,
                         const std::filesystem::path& rulesPath, std::filesystem::path storagePath)
    : catalog_(catalog), graph_(graph), path_(std::filesystem::absolute(storagePath).lexically_normal()) {
    auto draft = Json::parse(ReadBounded(draftPath));
    if (draft.value("schemaVersion", "") == "catgirl.connection-weight-edit-fixture/1") {
        auto fixtureDraft = draft.at("draft");
        draft = std::move(fixtureDraft);
    } else if (draft.contains("fixture")) {
        auto fixtureDraft = draft.at("fixture").at("draft");
        draft = std::move(fixtureDraft);
    }
    draft_ = draft.dump();
    actors_ = draft.at("activeCharacterIds").get<std::vector<std::string>>();
    fieldScopes_ = Json::parse(ReadBounded(rulesPath)).at("fieldScopes");
    if (!actors_.empty()) actor_ = actors_.front();
    Reload();
}

EngineJson Connections::Call(EngineJson request) const {
#ifdef CGE_SCENE_CONNECTIONS
    if (!preferences_.is_null()) request["preferences"] = preferences_;
    auto response = catalog_.Scene(CGE_SCENE_CONNECTIONS, draft_, request.dump());
    if (response.at("schemaVersion") != "catgirl.scene-connections/1")
        throw std::runtime_error("Unsupported connection result from CatgirlEngine");
    return response;
#else
    throw std::runtime_error("The selected CatgirlEngine SDK has no connection authoring operation");
#endif
}

void Connections::Reload() {
    ++preferencesEpoch_;
    loaded_ = false;
    reloadRequired_ = false;
    ClearSelection();
    try {
        diskBytes_ = ReadSaved(path_);
        preferences_ = diskBytes_ ? Json::parse(*diskBytes_) : Json{};
        const auto result = Call({{"operation", "validate"}});
        loaded_ = Ok(result);
        feedback_ = loaded_ ? "" : "Saved preferences need review / " + StatusText(result);
    } catch (const std::exception& failure) {
        feedback_ = failure.what();
    }
}

std::string_view Connections::Scope() const { return Scopes.at(scope_); }
std::string_view Connections::Direction() const { return Directions.at(direction_); }

void Connections::SetScopeForSource() {
    bool scene = actors_.empty();
    const auto dimension = std::ranges::find_if(graph_.dimensions, [&](const Dimension& item) {
        return std::ranges::find(item.choices, source_) != item.choices.end();
    });
    if (dimension != graph_.dimensions.end() && dimension->name.starts_with("catalog.") &&
        fieldScopes_.value(dimension->name.substr(8), "") == "scene") scene = true;
    owner_ = scene ? "$scene" : actor_;
    direction_ = relations_ ? 3 : scene ? 1 : 0;
}

void Connections::Open(Vertex vertex) {
    if (vertex == NoItem) return;
    if (source_ == vertex) {
        Close();
        return;
    }
    source_ = vertex;
    relations_ = ConnectionWeightEditingAvailable;
    categories_ = false;
    scope_ = 0;
    search_.clear();
    type_.clear();
    axis_.clear();
    SetScopeForSource();
    offset_ = 0;
    ClearSelection();
    if (loaded_) feedback_.clear();
    Browse();
}

void Connections::Browse() {
    page_ = nullptr;
    if (!loaded_) return;
    Json request = {{"operation", "browse"}, {"source", graph_.At(source_).id}, {"owner", owner_},
        {"view", relations_ ? "relations" : "destinations"}, {"direction", Direction()},
        {"offset", offset_}, {"limit", Groups() ? 1 : PageCapacity()}};
    if (owner_ == "$scene" && !actor_.empty()) request["actor"] = actor_;
    if (!Scope().empty()) request["scope"] = Scope();
    if (!axis_.empty()) request["axis"] = axis_;
    if (!type_.empty()) request["type"] = type_;
    if (!search_.empty()) request["query"] = search_;
    page_ = Call(std::move(request));
    if (!Ok(page_)) feedback_ = StatusText(page_);
}

void Connections::ClearSelection() {
    link_ = highlighted_ = result_ = nullptr;
    field_ = ConnectionField::None;
    weight_.clear();
    authorable_ = override_ = confirmRemove_ = editingWeight_ = details_ = false;
}

void Connections::Close() {
    source_ = NoItem;
    page_ = nullptr;
    ClearSelection();
    ++uiRevision_;
}

void Connections::ExplainPendingReview() {
    feedback_ = "Finish or cancel the current review before leaving these results.";
    ++uiRevision_;
}

void Connections::Choose(const Json& row) {
    ClearSelection();
    link_ = row;
    authorable_ = row.at("canAuthor").get<bool>();
    override_ = row.at("origin") == "override";
    if (override_ && row.at("eligibility") != "unknown") highlighted_ = row;
    if (loaded_) feedback_.clear();
}

std::string Connections::LinkOwner() const {
    if (link_.at("from") == graph_.At(source_).id || link_.at("scope") == "scene") return owner_;
    return actor_;
}

void Connections::Cancel() {
    if (loaded_) {
        const auto reply = Call({{"operation", "cancel"}});
        feedback_ = reply.at("status") == "cancelled" || Ok(reply) ? "Preview cancelled" : StatusText(reply);
    }
    ClearSelection();
}

std::optional<double> Connections::ProposedWeight() const { return ReadWeight(weight_); }

bool Connections::CanStartWeightEdit() const {
    if (!ConnectionWeightEditingAvailable || !loaded_ || link_.is_null()) return false;
    if (authorable_) return true;
    if (!override_) return false;
    if (link_.at("eligibility") == "eligible") return true;
    return std::ranges::any_of(link_.at("reasons"), [](const Json& reason) {
        return reason.at("code") == "saved-preference";
    });
}

void Connections::SetSliderWeight(double fraction) {
    if (!ConnectionWeightEditingAvailable || !CanPreview() || reloadRequired_ || !std::isfinite(fraction)) return;
    FinishField(true);
    const auto value = std::lround(200.0 * std::clamp(fraction, 0.0, 1.0)) - 100;
    if (ProposedWeight() == static_cast<double>(value) / 100.0) return;
    weight_ = std::format("{:+.2f}", static_cast<double>(value) / 100.0);
    highlighted_ = result_ = nullptr;
    feedback_.clear();
    ++uiRevision_;
}

bool Connections::CanSave() const {
    return CanPreview() && !reloadRequired_ && !result_.is_null() && Ok(result_) &&
        result_.at("operation") == (override_ ? "preview-update" : "preview");
}

void Connections::Preview() {
    if (!CanPreview() || reloadRequired_) return;
    highlighted_ = result_ = nullptr;
    const auto weight = ProposedWeight();
    if (!weight) { feedback_ = "Enter a preference weight between -1 and +1"; return; }
    Json proposal = {{"from", link_.at("from")}, {"to", link_.at("to")}, {"scope", link_.at("scope")},
        {"direction", "directed"}, {"type", link_.at("type")}, {"weight", *weight}};
    result_ = Call({{"operation", override_ ? "preview-update" : "preview"}, {"owner", LinkOwner()},
        {"expectedRevision", RevisionOf(preferences_)}, {"link", std::move(proposal)}});
    if (Ok(result_)) highlighted_ = result_.at("link");
    feedback_ = Ok(result_) ? "Preview ready" : StatusText(result_);
}

void Connections::Publish(bool remove) {
    if (reloadRequired_ || (remove ? !CanRemove() || !confirmRemove_ : !CanSave())) return;
    Json proposal = {{"from", link_.at("from")}, {"to", link_.at("to")}, {"scope", link_.at("scope")},
        {"direction", "directed"}, {"type", link_.at("type")}};
    if (!remove) proposal["weight"] = result_.at("link").at("weight");
    const auto revision = NextRevision();
    const auto operation = remove ? "remove" : override_ ? "update" : "save";
    auto reply = Call({{"operation", operation}, {"owner", LinkOwner()},
        {"expectedRevision", RevisionOf(preferences_)}, {"nextRevision", revision}, {"link", std::move(proposal)}});
    if (!Ok(reply)) { feedback_ = StatusText(reply); return; }
    auto bytes = std::optional(reply.at("serialized").get<std::string>());
    auto next = std::move(reply.at("preferences"));
    ReplaceSaved(path_, diskBytes_, *bytes, revision);
    diskBytes_.swap(bytes);
    preferences_.swap(next);
    ++preferencesEpoch_;
    ClearSelection();
    offset_ = 0;
    feedback_ = remove ? "Preference reset to unreviewed" : "Preference saved";
    Browse();
}

std::string& Connections::FieldText() {
    if (field_ == ConnectionField::Search) return search_;
    if (field_ == ConnectionField::Type) return type_;
    return weight_;
}

void Connections::SelectField(ConnectionField field) {
    FinishField(true);
    field_ = field;
    savedText_ = FieldText();
}

void Connections::FinishField(bool keep) {
    if (field_ == ConnectionField::None) return;
    const auto field = field_;
    auto& value = FieldText();
    if (!keep) value = savedText_;
    const bool changed = value != savedText_;
    field_ = ConnectionField::None;
    if (!changed) return;
    if (field == ConnectionField::Weight) {
        highlighted_ = result_ = nullptr;
        feedback_.clear();
    } else {
        offset_ = 0;
        ClearSelection();
        Browse();
    }
}

void Connections::EditText(std::u32string_view text, bool erase, bool clear, bool finish, bool cancel) {
    if (field_ == ConnectionField::None) return;
    try {
        auto& value = FieldText();
        const auto original = value;
        if (clear) value.clear();
        if (erase && !value.empty()) {
            auto size = value.size() - 1;
            while (size > 0 && (static_cast<unsigned char>(value[size]) & 0xc0) == 0x80) --size;
            value.resize(size);
        }
        AppendText(value, text, field_ == ConnectionField::Weight ? 32 : 160);
        if (value != original && field_ == ConnectionField::Weight) highlighted_ = result_ = nullptr;
        if (finish || cancel) FinishField(!cancel);
        if (value != original || finish || cancel) ++uiRevision_;
    } catch (const std::exception& failure) {
        feedback_ = failure.what();
        ++uiRevision_;
    }
}

void Connections::Apply(Action action, Vertex node) {
    try {
        const bool leavesReview = action.kind == ActionKind::ConnectionsOpen || action.kind == ActionKind::ConnectionsSearch ||
            (action.kind == ActionKind::ConnectionsReload && !reloadRequired_) ||
            (ConnectionWeightEditingAvailable && (action.kind == ActionKind::ConnectionsView ||
                action.kind == ActionKind::ConnectionsCandidate || action.kind == ActionKind::ConnectionsPage ||
                action.kind == ActionKind::ConnectionsAxis || action.kind == ActionKind::ConnectionsActor ||
                action.kind == ActionKind::ConnectionsType || action.kind == ActionKind::ConnectionsDirection ||
                action.kind == ActionKind::ConnectionsScope));
        if (HasPendingReview() && leavesReview) {
            ExplainPendingReview();
            return;
        }
        if (action.kind == ActionKind::ConnectionsOpen) Open(node);
        else if (Visible(node)) {
            FinishField(true);
            bool refresh = false;
            switch (action.kind) {
            case ActionKind::ConnectionsReload: Reload(); refresh = true; break;
            case ActionKind::ConnectionsView:
                relations_ = !relations_; direction_ = relations_ ? 3 : owner_ == "$scene" ? 1 : 0;
                axis_.clear(); type_.clear();
                if (ConnectionWeightEditingAvailable) search_.clear();
                categories_ = false;
                refresh = true; break;
            case ActionKind::ConnectionsAxis:
                axis_ = action.index == NoItem ? "" : page_.at("groups").at(action.index).at("axis").get<std::string>();
                refresh = true; break;
            case ActionKind::ConnectionsDirection: direction_ = (direction_ + 1) % Directions.size(); refresh = true; break;
            case ActionKind::ConnectionsScope: scope_ = (scope_ + 1) % Scopes.size(); refresh = true; break;
            case ActionKind::ConnectionsActor: {
                const auto found = std::ranges::find(actors_, actor_);
                if (!actors_.empty()) actor_ = found == actors_.end() || found + 1 == actors_.end() ? actors_.front() : *(found + 1);
                if (owner_ != "$scene") owner_ = actor_;
                refresh = true;
                break;
            }
            case ActionKind::ConnectionsSearch: SelectField(ConnectionField::Search); break;
            case ActionKind::ConnectionsType: SelectField(ConnectionField::Type); break;
            case ActionKind::ConnectionsWeight:
                if (CanPreview() && !reloadRequired_) SelectField(ConnectionField::Weight);
                break;
            case ActionKind::ConnectionsEditWeight:
                if (CanStartWeightEdit()) {
                    editingWeight_ = true;
                    weight_ = override_ ? link_.at("weight").dump() : "0";
                    highlighted_ = result_ = nullptr;
                    feedback_.clear();
                }
                break;
            case ActionKind::ConnectionsDetails: details_ = !details_; break;
            case ActionKind::ConnectionsCategories: categories_ = !categories_; break;
            case ActionKind::ConnectionsCandidate: Choose(page_.at("rows").at(action.index)); break;
            case ActionKind::ConnectionsPage: offset_ = action.index; ClearSelection(); Browse(); break;
            case ActionKind::ConnectionsPreview: Preview(); break;
            case ActionKind::ConnectionsCancel: Cancel(); break;
            case ActionKind::ConnectionsSave: Publish(false); break;
            case ActionKind::ConnectionsRemove: confirmRemove_ = !confirmRemove_; break;
            case ActionKind::ConnectionsConfirmRemove: Publish(true); break;
            default: break;
            }
            if (refresh) { offset_ = 0; ClearSelection(); Browse(); }
        }
    } catch (const StalePreferenceRevision& failure) {
        reloadRequired_ = true;
        ++preferencesEpoch_;
        highlighted_ = result_ = nullptr;
        feedback_ = failure.what();
    } catch (const std::exception& failure) {
        feedback_ = failure.what();
    }
    ++uiRevision_;
}
}  // namespace explorer
