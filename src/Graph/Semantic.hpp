#pragma once

#include "Revision.hpp"
#include "Navigation.hpp"

#include <limits>
#include <span>
#include <unordered_set>

namespace explorer {
constexpr std::size_t NoItem = std::numeric_limits<std::size_t>::max();

struct SemanticGroup {
    std::string key, label;
    std::vector<Vertex> anchors;
};
struct SemanticMacro {
    std::string key, label;
    std::vector<SemanticGroup> groups;
    Placement placement;
};
struct SemanticAnchor {
    std::size_t macro, group;
    Vertex vertex, domain;
    std::string label;
    std::vector<Vertex> options;
};

class SemanticMap {
public:
    static SemanticMap Load(const Graph& graph, const std::filesystem::path& file, std::string_view datasetHash,
                            RevisionState* revision = nullptr);
    const SemanticAnchor* Anchor(Vertex vertex) const;
    const Placement& Place(Vertex vertex) const { return places_.at(vertex); }
    const std::vector<SemanticMacro>& Macros() const { return macros_; }
    const Box& Bounds() const { return bounds_; }
    std::size_t RegionAt(Vertex vertex) const { return regions_.at(vertex); }
    const std::vector<Vertex>& UnclassifiedRoots() const { return unclassifiedRoots_; }
    std::size_t UnclassifiedCount() const { return unclassifiedCount_; }
    std::size_t AnchorCount() const { return anchors_.size(); }
    bool IsSharedDomain(Vertex vertex) const { return sharedDomains_.contains(vertex); }
    const std::vector<std::string>& Tags(Vertex vertex) const { return tags_.at(vertex); }
    const std::vector<std::string>& ContentClasses() const { return classes_; }
    std::size_t MissingMappings() const { return missingMappings_; }
    const RevisionChanges& Changes() const { return changes_; }

private:
    std::vector<SemanticMacro> macros_;
    std::unordered_map<Vertex, SemanticAnchor> anchors_;
    std::unordered_set<Vertex> sharedDomains_;
    std::vector<Placement> places_;
    std::vector<std::size_t> regions_;
    std::vector<Vertex> unclassifiedRoots_;
    std::vector<std::vector<std::string>> tags_;
    std::vector<std::string> classes_;
    RevisionChanges changes_;
    Box bounds_{{-1, -1, -1}, {1, 1, 1}};
    std::size_t unclassifiedCount_ = 0, missingMappings_ = 0;
};

enum class ActionKind {
    Overview, Back, Macro, Group, Select, Relation, DismissRelation, Focus, Raw, ToggleBranch, FollowFrom, FollowTo, FollowScene,
    SidebarTab, SidebarTools, SourceDetails, KeywordSearch, KeywordScope, KeywordPage, KeywordResult,
    ManualLibrary, ManualBoth, ManualImported, ManualAuthored, ManualInspect, ManualFrom, ManualTo,
    ManualNew, ManualEdit, ManualUseFrom, ManualUseTo, ManualDirected, ManualUndirected, ManualTitle,
    ManualNote, ManualSave, ManualCancel, ManualDelete, ManualConfirmDelete, ManualCancelDelete, ManualRetry, ManualDiscard,
    ManualKind, ManualIntensity, ManualFilters, ManualDiagnostics, ManualUnclassified, ManualTypeFilter,
    ManualDirectionFilter, ManualIntensityFilter, ManualDomainFilter, ManualClassFilter, ManualRevision,
    ManualOriginFilter,
    RulePanel, RuleScopes, RuleScope, RuleToggle, RuleSource,
    SearchPanel, SearchScope, SearchEffective, SearchSeed, SearchRun, SearchCancel, SearchWitness, SceneProjection,
    ResetCluster, ResetClusters,
    WeightedPanel, WeightedCase, WeightedRanking, WeightedInput, WeightedCandidate, WeightedContribution, WeightedVertex,
    ConnectionsOpen, ConnectionsView, ConnectionsAxis, ConnectionsDirection, ConnectionsScope, ConnectionsActor,
    ConnectionsSearch, ConnectionsType, ConnectionsWeight, ConnectionsPage, ConnectionsCandidate,
    ConnectionsPreview, ConnectionsCancel, ConnectionsSave, ConnectionsRemove, ConnectionsConfirmRemove,
    ConnectionsReload, ConnectionsImported, ConnectionsEndpoint,
    ConnectionsEditWeight, ConnectionsDetails, ConnectionsCategories,
    DrawOpen, DrawRun, DrawClear, DrawSeed, DrawTemperature, DrawDomains, DrawDomain,
    DrawUnevaluated, DrawAlternatives, DrawAlternative, DrawConnection, DrawFocus,
};
enum class SidebarTab { Explore, Inspect, Calibrate };
struct Action {
    ActionKind kind;
    std::size_t index = NoItem;
    bool operator==(const Action&) const = default;
};

struct BrowseView {
    std::size_t macro = NoItem, group = NoItem;
    Vertex node = NoItem, axis = NoItem;
    std::size_t relation = NoItem;
    bool operator==(const BrowseView&) const = default;
};

class SceneHierarchy {
public:
    struct OpenedBranch { Vertex vertex; std::size_t stamp; };
    struct VisibilityChange { Vertex vertex, previous; };

    bool Collapsed(Vertex vertex) const;
    Vertex Representative(Vertex vertex) const { return representatives_.empty() ? vertex : representatives_.at(vertex); }
    bool Visible(Vertex vertex) const { return Representative(vertex) == vertex; }
    std::size_t HiddenDescendants(Vertex vertex) const { return hidden_.empty() ? 0 : hidden_.at(vertex); }
    std::span<const Vertex> Representatives() const {
        return hiddenCount_ ? std::span<const Vertex>(representatives_) : std::span<const Vertex>{};
    }
    std::span<const VisibilityChange> Changes() const { return changes_; }
    std::span<const Vertex> ChangedFolds() const { return changedFolds_; }
    std::size_t IndexBytes() const;
    std::size_t Revision() const { return revision_; }
    void Toggle(const Graph& graph, Vertex vertex);
    std::vector<OpenedBranch> Reveal(const Graph& graph, Vertex vertex);
    void Restore(const Graph& graph, std::span<const OpenedBranch> opened, Vertex restoredSelection);

private:
    struct Fold { bool closed; std::size_t stamp; };
    void Refresh(const Graph& graph, std::vector<Vertex> changedFolds);

    std::unordered_map<Vertex, Fold> folds_;
    std::vector<Vertex> representatives_;
    std::vector<std::size_t> hidden_;
    std::vector<VisibilityChange> changes_;
    std::vector<Vertex> changedFolds_;
    std::size_t hiddenCount_ = 0;
    std::size_t revision_ = 0;
};

class SemanticBrowser {
public:
    const BrowseView& View() const { return view_; }
    const SceneHierarchy& Hierarchy() const { return hierarchy_; }
    std::string Apply(const SemanticMap& map, const Graph& graph, Action action,
                      Navigation* navigation = nullptr, std::string_view authoredRelation = {});
    void BeginAuthoredInspection();
    void ScrollBy(int delta, int maximum);
    int Scroll() const { return scroll_; }
    bool CanGoBack() const { return !history_.empty(); }
    bool TabBack() const { return !history_.empty() && history_.back().tabOnly; }
    SidebarTab Tab() const { return tab_; }
    void SwitchTab(SidebarTab tab, bool remember = true);
    std::size_t SidebarRevision() const { return sidebarRevision_; }
    bool ToolsVisible() const { return toolsVisible_; }
    void ShowTools(bool visible);
    bool SourceDetailsVisible() const { return sourceDetailsVisible_; }
    void ToggleSourceDetails();
    bool DestinationSearch() const { return destinationSearch_; }
    void ToggleSearchScope();
    void BeginKeywords();
    void EditKeywords(const Graph& graph, std::u32string_view text, bool erase, bool clear, bool finish, bool cancel);
    void CloseKeywords();
    void SetKeywordPage(std::size_t offset);
    bool KeywordsVisible() const { return keywordsVisible_; }
    bool KeywordEditing() const { return keywordEditing_; }
    bool KeywordPending() const { return keywordEditing_ && keywordText_ != previousKeywordText_; }
    std::string KeywordText() const;
    std::span<const Vertex> KeywordMatches() const { return keywordMatches_; }
    std::size_t KeywordOffset() const { return keywordOffset_; }
    static constexpr std::size_t KeywordPageSize = 20;
    bool RulesVisible() const { return rulesVisible_; }
    bool SceneVisible() const { return sceneVisible_; }
    void ShowScene(bool visible) { sceneVisible_ = visible; }
    std::size_t RuleScope() const { return ruleScope_; }
    void ShowRules(bool visible) { rulesVisible_ = visible; }
    void SetRuleScope(std::size_t scope) { ruleScope_ = scope; }
    std::optional<pxPoint>& SidebarBackPress() { return sidebarBackPress_; }

private:
    struct HistoryEntry {
        BrowseView view;
        std::optional<CameraPose> camera;
        std::vector<SceneHierarchy::OpenedBranch> opened;
        std::string authoredRelation;
        int scroll, authoredReturnScroll;
        SidebarTab tab;
        bool tabOnly = false;
    };
    BrowseView view_;
    SceneHierarchy hierarchy_;
    std::vector<HistoryEntry> history_;
    int scroll_ = 0;
    int authoredReturnScroll_ = 0;
    SidebarTab tab_ = SidebarTab::Explore;
    bool toolsVisible_ = false, sourceDetailsVisible_ = false, destinationSearch_ = true;
    bool keywordsVisible_ = false, keywordEditing_ = false, wasKeywordsVisible_ = false;
    int keywordReturnScroll_ = 0;
    std::u32string keywordText_, previousKeywordText_;
    std::vector<Vertex> keywordMatches_;
    std::size_t sidebarRevision_ = 0, keywordOffset_ = 0;
    std::optional<pxPoint> sidebarBackPress_;
    bool rulesVisible_ = false, sceneVisible_ = false;
    std::size_t ruleScope_ = NoItem;
};
}  // namespace explorer
