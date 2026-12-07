#include "Semantic.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

namespace explorer {
namespace {
using Json = nlohmann::ordered_json;

std::string GroupLabel(std::string key) {
    bool capitalize = true;
    for (auto& character : key) {
        if (character == '_' || character == '-') { character = ' '; capitalize = true; }
        else if (capitalize) {
            if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
            capitalize = false;
        }
    }
    return key;
}

Placement PointPlacement(pxVec3 point, double radius) {
    return {point, {point - pxVec3(radius), point + pxVec3(radius)}, radius, 0};
}

std::size_t StableHash(std::string_view text) {
    std::size_t hash = 2166136261U;
    for (const auto byte : text) hash = (hash ^ static_cast<unsigned char>(byte)) * 16777619U;
    return hash;
}

std::optional<Vertex> Find(const Graph& graph, const std::string& id) {
    const auto found = graph.ids.find(id);
    return found == graph.ids.end() ? std::nullopt : std::optional(found->second);
}

Vertex DomainOf(const Graph& graph, const Dimension& axis) {
    if (axis.domain) return *axis.domain;
    if (axis.choices.empty()) return axis.axis;
    return graph.At(axis.choices.front()).parent.value_or(axis.axis);
}

std::wstring Wide(std::string_view value) {
    if (value.empty()) return {};
    const auto length = static_cast<int>(value.size());
    std::wstring result(MultiByteToWideChar(CP_UTF8, 0, value.data(), length, nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), length, result.data(), static_cast<int>(result.size()));
    return result;
}

std::wstring Wide(std::u32string_view value) {
    std::wstring result;
    for (auto point : value) {
        if (point <= 0xffff) result.push_back(static_cast<wchar_t>(point));
        else {
            point -= 0x10000;
            result.push_back(static_cast<wchar_t>(0xd800 + (point >> 10)));
            result.push_back(static_cast<wchar_t>(0xdc00 + (point & 0x3ff)));
        }
    }
    return result;
}

int FindKeyword(std::wstring_view text, std::wstring_view word) {
    if (text.empty()) return -1;
    return FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE | NORM_IGNORENONSPACE,
        text.data(), static_cast<int>(text.size()), word.data(), static_cast<int>(word.size()), nullptr, nullptr, nullptr, 0);
}
}

SemanticMap SemanticMap::Load(const Graph& graph, const std::filesystem::path& file, std::string_view datasetHash,
                              RevisionState* revision) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot open the semantic classification: " + file.string());
    const auto document = Json::parse(stream);
    const bool legacy = document.at("schema") == "catgirl.proposed-macro-overlay/1";
    if (!legacy && document.at("schema") != "catgirl.classification/1") {
        throw std::runtime_error("Unsupported semantic classification schema");
    }
    RevisionState session;
    auto& state = revision ? *revision : session;
    const auto& changes = state.Compare(graph, datasetHash);

    struct Metadata { std::string label; std::optional<Vertex> domain; };
    std::unordered_map<Vertex, Metadata> metadata;
    if (legacy) {
        for (const auto& item : document.at("anchors")) {
            const auto vertex = Find(graph, item.at("vertex"));
            if (!vertex) continue;
            metadata.emplace(*vertex, Metadata{item.at("label"), Find(graph, item.at("option_domain_vertex"))});
        }
    }
    std::unordered_map<Vertex, const Dimension*> axes;
    for (const auto& axis : graph.dimensions) axes.emplace(axis.axis, &axis);

    SemanticMap result;
    result.changes_ = changes;
    std::unordered_set<std::string> macroKeys;
    const auto makeMacro = [&](std::string key, std::string label) {
        if (key.empty() || key == "__unclassified" || !macroKeys.insert(key).second) {
            throw std::runtime_error("Invalid or duplicate classification region");
        }
        return SemanticMacro{std::move(key), std::move(label), {}, {}};
    };
    const auto attach = [&](std::size_t macro, std::size_t group, std::vector<Vertex>& members, Vertex vertex) {
        const auto& node = graph.At(vertex);
        const auto meta = metadata.find(vertex);
        const auto axis = axes.find(vertex);
        const auto domain = axis != axes.end() ? DomainOf(graph, *axis->second) :
            meta != metadata.end() ? meta->second.domain.value_or(vertex) : vertex;
        auto options = axis != axes.end() ? axis->second->choices : graph.At(domain).children;
        const auto label = meta != metadata.end() ? meta->second.label : node.label;
        if (!result.anchors_.emplace(vertex, SemanticAnchor{macro, group, vertex, domain, label, std::move(options)}).second) {
            throw std::runtime_error("Duplicate semantic classification for " + node.id);
        }
        members.push_back(vertex);
    };
    for (const auto& entry : document.at("macros")) {
        auto macro = makeMacro(entry.at("id"), entry.at("label"));
        for (const auto& group : entry.at("subdomains").items()) {
            const auto& definition = group.value();
            auto& row = macro.groups.emplace_back(SemanticGroup{
                group.key(), definition.is_array() ? GroupLabel(group.key()) : definition.at("label").get<std::string>(), {}});
            const auto& vertices = definition.is_array() ? definition : definition.at("vertices");
            for (const auto& id : vertices) {
                if (const auto vertex = Find(graph, id)) attach(result.macros_.size(), macro.groups.size() - 1, row.anchors, *vertex);
                else ++result.missingMappings_;
            }
        }
        result.macros_.push_back(std::move(macro));
    }
    SemanticMacro fallback{"__unclassified", "Unclassified axes", {{"axes", "Discovered dimensions", {}}}, {}};
    for (const auto& axis : graph.dimensions) {
        if (!result.anchors_.contains(axis.axis)) {
            attach(result.macros_.size(), 0, fallback.groups.front().anchors, axis.axis);
        }
    }
    if (!fallback.groups.front().anchors.empty()) result.macros_.push_back(std::move(fallback));

    for (const auto& [vertex, anchor] : result.anchors_) {
        if (anchor.domain == vertex) continue;
        const auto& axisId = graph.At(vertex).id;
        const auto& domainId = graph.At(anchor.domain).id;
        if (!domainId.starts_with(axisId + "/")) result.sharedDomains_.insert(anchor.domain);
    }

    result.places_.resize(graph.nodes.size());
    result.regions_.resize(graph.nodes.size(), NoItem);
    result.tags_.resize(graph.nodes.size());
    std::unordered_map<Vertex, std::vector<std::string>> localTags;
    if (document.contains("content")) {
        for (const auto& row : document.at("content").items()) {
            auto tags = row.value().get<std::vector<std::string>>();
            if (std::ranges::any_of(tags, [](const auto& tag) { return tag.empty(); })) throw std::runtime_error("An empty content class is invalid");
            if (const auto vertex = Find(graph, row.key())) localTags.emplace(*vertex, std::move(tags));
            else ++result.missingMappings_;
        }
    }

    bool first = true;
    for (auto& region : result.macros_) {
        const auto slot = state.RegionSlot(region.key);
        const pxVec3 center{(static_cast<double>(slot % 4) - 1.5) * 30.5,
                            15.0 - 30.0 * static_cast<double>(slot / 4), 0.0};
        const pxVec3 half{13.6, 10.9, 3.7};
        region.placement = {center, {center - half, center + half}, 2, 0};
        if (first) result.bounds_ = region.placement.volume;
        else {
            result.bounds_.low = glm::min(result.bounds_.low, center - half);
            result.bounds_.high = glm::max(result.bounds_.high, center + half);
        }
        first = false;
        for (const auto& group : region.groups) {
            for (const auto vertex : group.anchors) {
                const auto& id = graph.At(vertex).id;
                const auto ordinal = state.AnchorSlot(region.key, id);
                const auto slotInFace = ordinal % 20;
                const pxVec3 offset{-9.2 + 4.6 * (slotInFace % 5), 4.0 - 3.0 * (slotInFace / 5),
                                    1.5 + 0.6 * (ordinal % 3) - 0.72 * (ordinal / 20)};
                result.places_[vertex] = PointPlacement(state.Preserve(id, region.key, center + offset), 0.69);
            }
        }
    }

    // Work from the structural root in parent-first order. The nearest semantic
    // anchor and inherited tags carry through every hierarchy level without recursion.
    std::vector<std::pair<Vertex, Vertex>> pending{{graph.root, NoItem}};
    std::unordered_set<std::string> classes;
    for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
        const auto [vertex, inherited] = pending[cursor];
        const auto& node = graph.At(vertex);
        const auto* anchor = result.Anchor(vertex);
        const auto owner = anchor ? vertex : inherited;
        if (const auto own = localTags.find(vertex); own != localTags.end()) result.tags_[vertex] = own->second;
        else if (node.parent) result.tags_[vertex] = result.tags_[*node.parent];
        for (const auto& tag : result.tags_[vertex]) classes.insert(tag);
        if (owner != NoItem) result.regions_[vertex] = result.Anchor(owner)->macro;
        if (owner == NoItem && vertex != graph.root) ++result.unclassifiedCount_;
        if (!anchor) {
            const auto hash = StableHash(node.id);
            const auto center = owner != NoItem ? result.Place(owner).position :
                pxVec3{0.0, -30.0, 1.5};
            const auto bucket = owner == NoItem ? std::string{} : graph.At(owner).id;
            // Keep the prior layout's initial coordinates when opening an existing
            // catalog for the first time with a revision ledger.
            const pxVec3 shift{(static_cast<double>(hash % 13) - 6.0) * 0.18,
                               -1.4 - static_cast<double>((hash / 13) % 5) * 0.15,
                               1.8 + 0.22 * (hash % 7)};
            result.places_[vertex] = PointPlacement(state.Preserve(node.id, bucket, center + shift), 0.51);
        }
        for (const auto child : node.children) pending.emplace_back(child, owner);
    }

    std::vector<bool> classifiedSubtree(graph.nodes.size());
    for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
        const auto vertex = it->first;
        const auto& node = graph.At(vertex);
        classifiedSubtree[vertex] = classifiedSubtree[vertex] || result.RegionAt(vertex) != NoItem;
        if (node.parent) classifiedSubtree[*node.parent] = classifiedSubtree[*node.parent] || classifiedSubtree[vertex];
    }
    for (const auto& [vertex, owner] : pending) {
        const auto& parent = graph.At(vertex).parent;
        if (parent && !classifiedSubtree[vertex] && classifiedSubtree[*parent]) result.unclassifiedRoots_.push_back(vertex);
    }
    if (result.anchors_.empty()) result.unclassifiedRoots_ = graph.At(graph.root).children;
    result.classes_.assign(classes.begin(), classes.end());
    std::ranges::sort(result.classes_);
    return result;
}


const SemanticAnchor* SemanticMap::Anchor(Vertex vertex) const {
    const auto position = anchors_.find(vertex);
    return position == anchors_.end() ? nullptr : &position->second;
}

bool SceneHierarchy::Collapsed(Vertex vertex) const {
    const auto found = folds_.find(vertex);
    return found != folds_.end() && found->second.closed;
}

std::size_t SceneHierarchy::IndexBytes() const {
    return representatives_.capacity() * sizeof(Vertex) + hidden_.capacity() * sizeof(std::size_t) +
        changes_.capacity() * sizeof(VisibilityChange) + changedFolds_.capacity() * sizeof(Vertex);
}

void SceneHierarchy::Refresh(const Graph& graph, std::vector<Vertex> changedFolds) {
    ++revision_;
    changes_.clear();
    changedFolds_ = std::move(changedFolds);
    if (representatives_.empty()) {
        representatives_.resize(graph.nodes.size());
        for (Vertex vertex = 0; vertex < representatives_.size(); ++vertex) representatives_[vertex] = vertex;
        hidden_.resize(graph.nodes.size());
    }
    const std::unordered_set<Vertex> changed(changedFolds_.begin(), changedFolds_.end());
    std::vector<Vertex> pending;
    for (const auto vertex : changed) {
        auto ancestor = graph.At(vertex).parent;
        while (ancestor && !changed.contains(*ancestor)) ancestor = graph.At(*ancestor).parent;
        if (!ancestor) pending.push_back(vertex);
    }
    while (!pending.empty()) {
        const auto vertex = pending.back();
        pending.pop_back();
        const auto& node = graph.At(vertex);
        const auto previous = representatives_[vertex];
        auto& representative = representatives_[vertex];
        representative = vertex;
        if (node.parent) {
            const auto parent = *node.parent;
            if (!Visible(parent) || Collapsed(parent)) representative = Representative(parent);
        }
        if (representative != previous) {
            changes_.push_back({vertex, previous});
            if (previous != vertex) { --hidden_[previous]; --hiddenCount_; }
            if (representative != vertex) { ++hidden_[representative]; ++hiddenCount_; }
        }
        pending.insert(pending.end(), node.children.begin(), node.children.end());
    }
}

void SceneHierarchy::Toggle(const Graph& graph, Vertex vertex) {
    if (!Visible(vertex) || graph.At(vertex).children.empty()) return;
    folds_.insert_or_assign(vertex, Fold{!Collapsed(vertex), revision_ + 1});
    Refresh(graph, {vertex});
}

std::vector<SceneHierarchy::OpenedBranch> SceneHierarchy::Reveal(const Graph& graph, Vertex vertex) {
    std::vector<OpenedBranch> opened;
    if (Visible(vertex)) return opened;
    std::vector<Vertex> roots;
    for (auto parent = graph.At(vertex).parent; parent; parent = graph.At(*parent).parent) {
        const auto found = folds_.find(*parent);
        if (found == folds_.end() || !found->second.closed) continue;
        found->second = {false, revision_ + 1};
        opened.push_back({*parent, revision_ + 1});
        roots.push_back(*parent);
    }
    if (!roots.empty()) Refresh(graph, std::move(roots));
    return opened;
}

void SceneHierarchy::Restore(const Graph& graph, std::span<const OpenedBranch> opened, Vertex restoredSelection) {
    std::vector<Vertex> roots;
    for (const auto& branch : opened) {
        auto& fold = folds_.at(branch.vertex);
        // Explicit changes made after the reveal take precedence over Back.
        if (fold.stamp != branch.stamp) continue;
        fold = {true, revision_ + 1};
        roots.push_back(branch.vertex);
    }
    if (restoredSelection != NoItem) {
        for (auto parent = graph.At(restoredSelection).parent; parent; parent = graph.At(*parent).parent) {
            if (!Collapsed(*parent)) continue;
            folds_.at(*parent) = {false, revision_ + 1};
            roots.push_back(*parent);
        }
    }
    if (!roots.empty()) Refresh(graph, std::move(roots));
}

std::string SemanticBrowser::Apply(const SemanticMap& map, const Graph& graph, Action action,
                                   Navigation* navigation, std::string_view authoredRelation) {
    if (action.kind == ActionKind::DismissRelation) {
        if (view_.relation == NoItem) {
            scroll_ = authoredReturnScroll_;
        } else {
            view_.relation = NoItem;
            if (!history_.empty() && !history_.back().tabOnly && history_.back().view == view_) {
                scroll_ = history_.back().scroll;
                history_.pop_back();
            } else {
                scroll_ = 0;
            }
        }
        return {};
    }
    if (action.kind == ActionKind::Back) {
        if (history_.empty()) return {};
        auto entry = std::move(history_.back());
        history_.pop_back();
        view_ = entry.view;
        scroll_ = entry.scroll;
        authoredReturnScroll_ = entry.authoredReturnScroll;
        tab_ = entry.tab;
        if (!entry.tabOnly) hierarchy_.Restore(graph, entry.opened, view_.node);
        ++sidebarRevision_;
        if (navigation && entry.camera) navigation->Restore(*entry.camera);
        return std::move(entry.authoredRelation);
    }
    if (action.kind == ActionKind::ToggleBranch) {
        if (action.index != NoItem) hierarchy_.Toggle(graph, action.index);
        return {};
    }

    auto next = view_;
    auto tab = tab_;
    switch (action.kind) {
    case ActionKind::Overview: next = {}; tab = SidebarTab::Explore; break;
    case ActionKind::Macro:
        (void)map.Macros().at(action.index);
        next = {};
        next.macro = action.index;
        tab = SidebarTab::Explore;
        break;
    case ActionKind::Group:
        (void)map.Macros().at(next.macro).groups.at(action.index);
        next.group = action.index;
        next.node = next.axis = next.relation = NoItem;
        tab = SidebarTab::Explore;
        break;
    case ActionKind::Raw:
        next = {};
        next.node = graph.root;
        tab = SidebarTab::Explore;
        break;
    case ActionKind::Select:
        (void)graph.At(action.index);
        next.node = action.index;
        next.relation = NoItem;
        tab = SidebarTab::Inspect;
        if (const auto* anchor = map.Anchor(next.node)) {
            next.axis = anchor->vertex;
            next.macro = anchor->macro;
            next.group = anchor->group;
        }
        break;
    case ActionKind::Relation:
        (void)graph.edges.at(action.index);
        next.relation = action.index;
        tab = SidebarTab::Inspect;
        break;
    default:
        return {};
    }
    if (next == view_ && tab == tab_ && authoredRelation.empty()) return {};
    auto opened = next.node == NoItem ? std::vector<SceneHierarchy::OpenedBranch>{} : hierarchy_.Reveal(graph, next.node);
    history_.push_back({view_, navigation ? std::optional(navigation->Pose()) : std::nullopt,
                        std::move(opened), std::string(authoredRelation), scroll_, authoredReturnScroll_, tab_});
    view_ = next;
    SwitchTab(tab, false);
    scroll_ = 0;
    return {};
}

void SemanticBrowser::SwitchTab(SidebarTab tab, bool remember) {
    if (tab == tab_) return;
    CloseKeywords();
    if (remember) history_.push_back({view_, {}, {}, {}, scroll_, authoredReturnScroll_, tab_, true});
    tab_ = tab;
    scroll_ = 0;
    toolsVisible_ = false;
    ++sidebarRevision_;
}

void SemanticBrowser::ShowTools(bool visible) {
    if (toolsVisible_ == visible) return;
    toolsVisible_ = visible;
    scroll_ = 0;
    ++sidebarRevision_;
}

void SemanticBrowser::ToggleSourceDetails() {
    sourceDetailsVisible_ = !sourceDetailsVisible_;
    if (!sourceDetailsVisible_) scroll_ = 0;
    ++sidebarRevision_;
}

void SemanticBrowser::ToggleSearchScope() {
    CloseKeywords();
    destinationSearch_ = !destinationSearch_;
    ++sidebarRevision_;
}

void SemanticBrowser::BeginKeywords() {
    if (keywordEditing_) return;
    wasKeywordsVisible_ = keywordsVisible_;
    if (!keywordsVisible_) keywordReturnScroll_ = scroll_;
    keywordsVisible_ = keywordEditing_ = true;
    previousKeywordText_ = keywordText_;
    toolsVisible_ = false;
    scroll_ = 0;
    ++sidebarRevision_;
}

void SemanticBrowser::CloseKeywords() {
    if (!keywordsVisible_) return;
    if (keywordEditing_) keywordText_ = std::move(previousKeywordText_);
    keywordsVisible_ = keywordEditing_ = false;
    scroll_ = keywordReturnScroll_;
    ++sidebarRevision_;
}

std::string SemanticBrowser::KeywordText() const {
    const auto value = Wide(keywordText_);
    if (value.empty()) return {};
    const auto length = static_cast<int>(value.size());
    std::string result(WideCharToMultiByte(CP_UTF8, 0, value.data(), length, nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), length, result.data(), static_cast<int>(result.size()), nullptr, nullptr);
    return result;
}

void SemanticBrowser::EditKeywords(const Graph& graph, std::u32string_view text, bool erase, bool clear, bool finish,
                                   bool cancel) {
    if (cancel) {
        keywordText_ = std::move(previousKeywordText_);
        keywordEditing_ = false;
        if (!wasKeywordsVisible_) CloseKeywords();
    } else {
        if (clear) keywordText_.clear();
        if (erase && !keywordText_.empty()) keywordText_.pop_back();
        for (const auto point : text)
            if (keywordText_.size() < 160 && point >= 32 && point != 127 && point <= 0x10ffff &&
                (point < 0xd800 || point > 0xdfff)) keywordText_.push_back(point);
        if (finish) {
            keywordEditing_ = false;
            keywordOffset_ = 0;
            keywordMatches_.clear();
            std::vector<std::wstring> words;
            for (std::wistringstream stream{Wide(keywordText_)}; stream;) {
                std::wstring word;
                if (stream >> word) words.push_back(std::move(word));
            }
            std::vector<std::pair<int, Vertex>> ranked;
            if (!words.empty()) for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
                const auto& node = graph.At(vertex);
                const auto label = Wide(node.label);
                const auto id = Wide(node.id);
                const auto key = label + L" " + id + L" " + Wide(node.sourceId);
                if (!std::ranges::all_of(words, [&](const auto& word) { return FindKeyword(key, word) >= 0; })) continue;
                int rank = 2;
                if (words.size() == 1 && (label.size() == words.front().size() || id.size() == words.front().size()) &&
                    ((label.size() == words.front().size() && FindKeyword(label, words.front()) == 0) ||
                     (id.size() == words.front().size() && FindKeyword(id, words.front()) == 0))) rank = 0;
                else if (FindKeyword(label, words.front()) == 0) rank = 1;
                ranked.emplace_back(rank, vertex);
            }
            std::ranges::sort(ranked);
            for (const auto& [rank, vertex] : ranked) keywordMatches_.push_back(vertex);
        }
    }
    if (!text.empty() || erase || clear || finish || cancel) ++sidebarRevision_;
}

void SemanticBrowser::SetKeywordPage(std::size_t offset) {
    if (offset >= keywordMatches_.size()) return;
    keywordOffset_ = offset;
    scroll_ = 0;
    ++sidebarRevision_;
}

void SemanticBrowser::ScrollBy(int delta, int maximum) {
    scroll_ = std::clamp(scroll_ + delta, 0, maximum);
}

void SemanticBrowser::BeginAuthoredInspection() {
    authoredReturnScroll_ = scroll_;
    scroll_ = 0;
}
}  // namespace explorer
