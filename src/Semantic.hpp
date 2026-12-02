#pragma once

#include "Layout.hpp"

#include <limits>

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
    static SemanticMap Load(const Graph& graph, const std::filesystem::path& file, std::string_view datasetHash);
    const SemanticAnchor* Anchor(Vertex vertex) const;
    const Placement& Place(Vertex vertex) const { return places_.at(vertex); }
    const std::vector<SemanticMacro>& Macros() const { return macros_; }

private:
    std::vector<SemanticMacro> macros_;
    std::unordered_map<Vertex, SemanticAnchor> anchors_;
    std::vector<Placement> places_;
};

enum class ActionKind {
    Overview, Back, Macro, Group, Select, Relation, Focus, Raw,
    ManualLibrary, ManualBoth, ManualImported, ManualAuthored, ManualInspect, ManualFrom, ManualTo,
    ManualNew, ManualEdit, ManualUseFrom, ManualUseTo, ManualDirected, ManualUndirected, ManualTitle,
    ManualNote, ManualSave, ManualCancel, ManualDelete, ManualConfirmDelete, ManualCancelDelete, ManualRetry, ManualDiscard,
};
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

class SemanticBrowser {
public:
    const BrowseView& View() const { return view_; }
    void Apply(const SemanticMap& map, const Graph& graph, Action action);
    void ScrollBy(int delta, int maximum);
    int Scroll() const { return scroll_; }
    bool CanGoBack() const { return !history_.empty(); }

private:
    BrowseView view_;
    std::vector<BrowseView> history_;
    int scroll_ = 0;
};
}  // namespace explorer
