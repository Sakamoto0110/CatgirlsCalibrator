#pragma once

#include "RelationView.hpp"

namespace explorer {
enum class TextField { None, Title, Note, Intensity };

class ManualEditor {
public:
    ManualEditor(LinkOverlay& overlay, const Graph& graph);

    std::optional<Vertex> Apply(Action action, Vertex selected, const Graph& graph, const SemanticMap& map);
    void LeaveDetails();
    void Type(std::u32string_view text);
    void Backspace();
    void ClearText();
    void Blur();
    const LinkOverlay& Overlay() const { return overlay_; }
    const LinkFields* Draft() const { return draft_ ? &*draft_ : nullptr; }
    const ManualLink* Inspected() const;
    const std::string& Feedback() const { return feedback_; }
    const std::string& Id() const { return inspected_; }
    LinkFilter Filter() const { return query_.origin; }
    const RelationQuery& Query() const { return query_; }
    const std::vector<std::string>& Types() const { return types_; }
    const std::string& IntensityText() const { return intensityText_; }
    bool Filters() const { return filters_; }
    bool Diagnostics() const { return diagnostics_; }
    bool Unclassified() const { return unclassified_; }
    bool RevisionView() const { return revisionView_; }
    TextField Field() const { return field_; }
    bool Library() const { return library_; }
    bool ConfirmDelete() const { return confirmDelete_; }
    bool Editing() const { return !editing_.empty(); }
    std::size_t Revision() const { return revision_; }

private:
    std::string* ActiveText();
    void Submit();

    LinkOverlay& overlay_;
    std::optional<LinkFields> draft_;
    std::string inspected_, editing_, feedback_;
    std::optional<ActionKind> inspectionOrigin_;
    RelationQuery query_;
    std::vector<std::string> types_;
    std::string intensityText_;
    bool filters_ = false, diagnostics_ = false, unclassified_ = false, revisionView_ = false;
    TextField field_ = TextField::None;
    bool library_ = false, confirmDelete_ = false;
    std::size_t revision_ = 0;
};
}  // namespace explorer
