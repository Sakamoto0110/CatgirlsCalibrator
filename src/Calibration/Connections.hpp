#pragma once

#include "Engine.hpp"
#include "Semantic.hpp"

namespace explorer {
#ifdef CGE_SCENE_CONNECTIONS
inline constexpr bool ConnectionsAvailable = true;
#else
inline constexpr bool ConnectionsAvailable = false;
#endif

#if defined(CGE_SCENE_CONNECTIONS) && defined(EXPLORER_CONNECTION_WEIGHT_EDIT)
inline constexpr bool ConnectionWeightEditingAvailable = true;
#else
inline constexpr bool ConnectionWeightEditingAvailable = false;
#endif

enum class ConnectionField { None, Search, Type, Weight };

class Connections {
public:
    Connections(const EngineCatalog& catalog, const Graph& graph, const std::filesystem::path& draftPath,
                const std::filesystem::path& rulesPath, std::filesystem::path storagePath);

    void Apply(Action action, Vertex node);
    void EditText(std::u32string_view text, bool erase, bool clear, bool finish, bool cancel);
    void Close();
    void SetSliderWeight(double fraction);
    std::optional<double> ProposedWeight() const;
    bool CanStartWeightEdit() const;
    bool Details() const { return details_; }
    bool CategoriesVisible() const { return categories_; }
    bool ReloadRequired() const { return reloadRequired_; }
    Vertex Source() const { return source_; }
    bool Visible(Vertex node) const { return node != NoItem && source_ == node; }
    ConnectionField Field() const { return field_; }
    std::size_t Revision() const { return uiRevision_; }
    const EngineJson& Page() const { return page_; }
    const EngineJson& Result() const { return result_; }
    const EngineJson& Preferences() const { return preferences_; }
    const std::string& Draft() const { return draft_; }
    const EngineJson& FieldScopes() const { return fieldScopes_; }
    std::size_t PreferencesEpoch() const { return preferencesEpoch_; }
    const EngineJson* Link() const { return link_.is_null() ? nullptr : &link_; }
    const EngineJson* Highlight() const { return highlighted_.is_null() ? nullptr : &highlighted_; }
    const std::string& Feedback() const { return feedback_; }
    const std::string& Owner() const { return owner_; }
    const std::string& Actor() const { return actor_; }
    const std::string& Search() const { return search_; }
    const std::string& Type() const { return type_; }
    const std::string& Weight() const { return weight_; }
    const std::string& Axis() const { return axis_; }
    std::string_view Scope() const;
    std::string_view Direction() const;
    bool Relations() const { return relations_; }
    std::size_t PageCapacity() const { return ConnectionWeightEditingAvailable && relations_ ? 16 : 8; }
    bool Groups() const { return !relations_ && axis_.empty() && search_.empty(); }
    bool ReadOnly() const { return !loaded_; }
    bool CanPreview() const { return (ConnectionWeightEditingAvailable ? editingWeight_ : authorable_) && loaded_; }
    bool CanSave() const;
    bool CanRemove() const { return override_ && loaded_; }
    bool HasPendingReview() const {
        return (CanPreview() && (ConnectionWeightEditingAvailable || !weight_.empty())) || confirmRemove_;
    }
    void ExplainPendingReview();
    bool ConfirmingRemove() const { return confirmRemove_; }
    std::size_t ActorCount() const { return actors_.size(); }

private:
    EngineJson Call(EngineJson request) const;
    void Open(Vertex vertex);
    void Reload();
    void Browse();
    void Choose(const EngineJson& row);
    void Cancel();
    void Preview();
    void Publish(bool remove);
    void SelectField(ConnectionField field);
    void FinishField(bool keep);
    std::string& FieldText();
    std::string LinkOwner() const;
    void ClearSelection();
    void SetScopeForSource();

    const EngineCatalog& catalog_;
    const Graph& graph_;
    std::filesystem::path path_;
    std::string draft_, search_, type_, weight_, axis_, owner_, actor_, savedText_, feedback_;
    std::vector<std::string> actors_;
    EngineJson fieldScopes_, preferences_, page_, result_, link_, highlighted_;
    std::optional<std::string> diskBytes_;
    Vertex source_ = NoItem;
    std::size_t uiRevision_ = 0, direction_ = 0, scope_ = 0, offset_ = 0;
    std::size_t preferencesEpoch_ = 0;
    ConnectionField field_ = ConnectionField::None;
    bool loaded_ = false, relations_ = false, authorable_ = false, override_ = false, confirmRemove_ = false;
    bool editingWeight_ = false, details_ = false, categories_ = false, reloadRequired_ = false;
};
}  // namespace explorer
