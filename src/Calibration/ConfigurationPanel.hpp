#pragma once

#include "ConfigurationSearch.hpp"

namespace explorer {
// Inspector state is separate from the draft and from the search stack.
class ConfigurationPanel {
public:
    void Show(bool visible);
    bool Visible() const { return visible_; }
    bool Includes(std::size_t domain) const;
    void ToggleScope(std::size_t domain);
    std::span<const std::size_t> Scopes() const { return scopes_; }
    void ToggleEffective();
    bool EffectiveOnly() const { return effective_; }
    void IncrementSeed();
    std::uint64_t Seed() const { return seed_; }
    void Run(const Graph& graph, const ConstraintSession& draft, SearchMode mode);
    void Advance();
    void Cancel();
    void Choose(std::size_t witness);
    std::size_t Witness() const { return witness_; }
    std::size_t Revision() const { return revision_; }
    std::size_t DraftRevision() const { return draftRevision_; }
    const SearchReport* Report() const { return search_ ? &search_->Report() : nullptr; }
    std::string_view Error() const { return error_; }

private:
    std::vector<std::size_t> scopes_;
    std::unique_ptr<ConfigurationSearch> search_;
    std::string error_;
    std::uint64_t seed_ = 42;
    std::size_t witness_ = 0, revision_ = 0, draftRevision_ = 0;
    bool visible_ = false, effective_ = false;
};
}  // namespace explorer
