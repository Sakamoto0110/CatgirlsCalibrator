#include "ManualEditor.hpp"

namespace explorer {
namespace {
std::string Utf8(char32_t value) {
    std::string encoded;
    const auto byte = [](char32_t ch) { return static_cast<char>(ch); };
    const auto low = [&](unsigned shift) { return byte(0x80 | ((value >> shift) & 0x3f)); };
    if (value < 0x20 || value == 0x7f || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return encoded;
    if (value < 0x80) return std::string(1, byte(value));
    if (value < 0x800) return {byte(0xc0 | (value >> 6)), low(0)};
    if (value < 0x10000) return {byte(0xe0 | (value >> 12)), low(6), low(0)};
    return {byte(0xf0 | (value >> 18)), low(12), low(6), low(0)};
}
}

const ManualLink* ManualEditor::Inspected() const {
    return inspected_.empty() ? nullptr : overlay_.Find(inspected_);
}

std::optional<Vertex> ManualEditor::Apply(Action action, Vertex selected, const Graph& graph) {
    const auto* link = Inspected();
    ++revision_;
    try {
        switch (action.kind) {
        case ActionKind::ManualLibrary:
            library_ = true;
            if (filter_ == LinkFilter::Imported) filter_ = LinkFilter::Authored;
            inspected_.clear();
            confirmDelete_ = false;
            Blur();
            break;
        case ActionKind::ManualBoth:
        case ActionKind::ManualImported:
        case ActionKind::ManualAuthored:
            filter_ = action.kind == ActionKind::ManualBoth ? LinkFilter::Both :
                action.kind == ActionKind::ManualImported ? LinkFilter::Imported : LinkFilter::Authored;
            if (filter_ == LinkFilter::Imported) {
                inspected_.clear();
                confirmDelete_ = false;
                library_ = false;
            }
            break;
        case ActionKind::ManualInspect:
            inspected_ = overlay_.Links().at(action.index).id;
            confirmDelete_ = false;
            library_ = false;
            if (filter_ == LinkFilter::Imported) filter_ = LinkFilter::Both;
            Blur();
            break;
        case ActionKind::ManualFrom:
        case ActionKind::ManualTo:
            if (link) {
                const auto endpoints = overlay_.Resolve(link->fields);
                LeaveDetails();
                return action.kind == ActionKind::ManualFrom ? endpoints.from : endpoints.to;
            }
            break;
        case ActionKind::ManualNew:
            if (!overlay_.Writable() || selected == NoItem || draft_) break;
            draft_ = LinkFields{};
            draft_->from = graph.At(selected).id;
            editing_.clear();
            LeaveDetails();
            feedback_.clear();
            break;
        case ActionKind::ManualEdit:
            if (!link || !overlay_.Writable() || draft_) break;
            draft_ = link->fields;
            editing_ = link->id;
            confirmDelete_ = false;
            feedback_.clear();
            break;
        case ActionKind::ManualUseFrom:
        case ActionKind::ManualUseTo:
            if (draft_ && selected != NoItem) {
                auto& endpoint = action.kind == ActionKind::ManualUseFrom ? draft_->from : draft_->to;
                endpoint = graph.At(selected).id;
                feedback_.clear();
                Blur();
            }
            break;
        case ActionKind::ManualDirected:
        case ActionKind::ManualUndirected:
            if (draft_) draft_->direction = action.kind == ActionKind::ManualDirected ? LinkDirection::Directed : LinkDirection::Undirected;
            Blur();
            break;
        case ActionKind::ManualTitle:
        case ActionKind::ManualNote:
            if (draft_) field_ = action.kind == ActionKind::ManualTitle ? TextField::Title : TextField::Note;
            break;
        case ActionKind::ManualSave:
            if (draft_) Submit();
            break;
        case ActionKind::ManualCancel:
            draft_.reset();
            editing_.clear();
            field_ = TextField::None;
            feedback_.clear();
            break;
        case ActionKind::ManualDelete:
            if (link && overlay_.Writable() && !draft_) confirmDelete_ = true;
            break;
        case ActionKind::ManualCancelDelete:
            confirmDelete_ = false;
            break;
        case ActionKind::ManualConfirmDelete:
            if (link && confirmDelete_) {
                overlay_.Remove(inspected_);
                inspected_.clear();
                library_ = true;
                confirmDelete_ = false;
                feedback_ = overlay_.Save() ? "Authored link removed and saved" : "Removal pending";
            }
            break;
        case ActionKind::ManualRetry:
            feedback_ = overlay_.Save() ? "Pending changes saved" : "Changes are still pending";
            break;
        case ActionKind::ManualDiscard:
            overlay_.DiscardPending();
            LeaveDetails();
            feedback_ = "Restored the last saved overlay";
            break;
        default:
            break;
        }
    } catch (const std::exception& error) {
        feedback_ = error.what();
    }
    return std::nullopt;
}

void ManualEditor::Submit() {
    if (editing_.empty()) inspected_ = overlay_.Create(*draft_);
    else {
        overlay_.Edit(editing_, *draft_);
        inspected_ = editing_;
    }
    const auto saved = overlay_.Save();
    feedback_ = saved ? (editing_.empty() ? "Authored link created and saved" : "Authored link updated and saved") :
        "Authored link pending";
    draft_.reset();
    editing_.clear();
    field_ = TextField::None;
    if (filter_ == LinkFilter::Imported) filter_ = LinkFilter::Both;
}

void ManualEditor::LeaveDetails() {
    if (library_ || !inspected_.empty() || confirmDelete_ || field_ != TextField::None) ++revision_;
    inspected_.clear();
    library_ = false;
    confirmDelete_ = false;
    field_ = TextField::None;
}

std::string* ManualEditor::ActiveText() {
    if (!draft_ || field_ == TextField::None) return nullptr;
    return field_ == TextField::Title ? &draft_->title : &draft_->note;
}

void ManualEditor::Type(std::u32string_view text) {
    auto* field = ActiveText();
    if (!field || text.empty()) return;
    const std::size_t limit = field_ == TextField::Title ? 160 : 640;
    for (const auto codepoint : text) {
        const auto bytes = Utf8(codepoint);
        if (field->size() + bytes.size() <= limit) field->append(bytes);
    }
    ++revision_;
}

void ManualEditor::Backspace() {
    auto* field = ActiveText();
    if (!field || field->empty()) return;
    std::size_t start = field->size() - 1;
    while (start > 0 && (static_cast<unsigned char>((*field)[start]) & 0xc0) == 0x80) --start;
    field->erase(start);
    ++revision_;
}

void ManualEditor::ClearText() {
    if (auto* field = ActiveText()) {
        field->clear();
        ++revision_;
    }
}

void ManualEditor::Blur() {
    if (field_ != TextField::None) {
        field_ = TextField::None;
        ++revision_;
    }
}
}  // namespace explorer
