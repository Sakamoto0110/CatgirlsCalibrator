#pragma once

#include "ManualLinks.hpp"
#include "Semantic.hpp"

namespace explorer {
enum class LinkFilter { Both, Imported, Authored };
enum class TextField { None, Title, Note };

class ManualEditor {
public:
    explicit ManualEditor(LinkOverlay& overlay) : overlay_(overlay) {}

    std::optional<Vertex> Apply(Action action, Vertex selected, const Graph& graph);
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
    LinkFilter Filter() const { return filter_; }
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
    LinkFilter filter_ = LinkFilter::Both;
    TextField field_ = TextField::None;
    bool library_ = false, confirmDelete_ = false;
    std::size_t revision_ = 0;
};
}  // namespace explorer
