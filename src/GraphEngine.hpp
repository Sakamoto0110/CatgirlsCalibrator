#pragma once

#include "Constraints.hpp"

#include <CatgirlGraphEngine/CatgirlGraphEngine.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <stdexcept>
#include <string_view>

namespace explorer {
using EngineJson = nlohmann::json;

cge_utf8 EngineInput(std::string_view text);
std::string_view EngineText(cge_utf8 view);
std::string ReadEngineInput(const std::filesystem::path& path);

class EngineOutput {
public:
    cge_buffer** Result() { return &result_; }
    cge_buffer** Error() { return &error_; }
    void Check(cge_status status) const;
    EngineJson Read(cge_status status) const;
    EngineOutput() = default;
    ~EngineOutput();
    EngineOutput(const EngineOutput&) = delete;
    EngineOutput& operator=(const EngineOutput&) = delete;

private:
    cge_buffer* result_ = nullptr;
    cge_buffer* error_ = nullptr;
};

class EngineCatalog {
public:
    static EngineCatalog FromGraph(const std::filesystem::path& path);
    static EngineCatalog FromGraphJson(std::string_view graph);
    static EngineCatalog FromScene(const std::filesystem::path& directory);
    const cge_catalog* Get() const { return catalog_.get(); }
    EngineJson ReadGraph(cge_graph_section section, uint64_t first = 0, uint64_t count = 0) const;
    EngineJson Scene(cge_scene_operation operation, std::string_view input,
                     std::string_view request = {}) const;

private:
    EngineCatalog(std::string_view manifest, std::string_view graph, std::string_view rules);
    std::shared_ptr<cge_catalog> catalog_;
};

// The visual graph can keep its own vertex order. The engine speaks canonical IDs.
Vertex EngineVertex(const Graph& graph, const EngineJson& id);
ConstraintScope ReadEngineScope(const Graph& graph, const EngineJson& row);
std::optional<ConstraintReason> ReadEngineReason(const Graph& graph, const EngineJson& row);
EngineJson WriteEngineScope(const Graph& graph, ConstraintScope scope);

template<class Value>
Value ReadEngineEnum(const EngineJson& row, std::initializer_list<std::pair<std::string_view, Value>> options) {
    const auto& name = row.get_ref<const std::string&>();
    for (const auto& [key, value] : options)
        if (key == name) return value;
    throw std::runtime_error("Unexpected CatgirlGraphEngine value: " + name);
}
}  // namespace explorer
