#include "GraphEngine.hpp"

#include <fstream>
#include <limits>
#include <stdexcept>

namespace explorer {
cge_utf8 EngineInput(std::string_view text) { return {text.data(), text.size()}; }

std::string_view EngineText(cge_utf8 view) {
    if (!view.size) return {};
    if (!view.data || view.size > std::numeric_limits<std::size_t>::max())
        throw std::runtime_error("Invalid CatgirlGraphEngine text buffer");
    return {view.data, static_cast<std::size_t>(view.size)};
}

std::string ReadEngineInput(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0) throw std::runtime_error("Cannot read engine input: " + path.string());
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(bytes.data(), size)) throw std::runtime_error("Cannot read engine input: " + path.string());
    return bytes;
}

EngineOutput::~EngineOutput() {
    cge_v1_buffer_release(result_);
    cge_v1_buffer_release(error_);
}

void EngineOutput::Check(cge_status status) const {
    if (status == CGE_OK) return;
    const auto detail = error_ ? EngineText(cge_v1_buffer_view(error_)) : std::string_view{};
    auto message = detail.empty() ? "CatgirlGraphEngine error " + std::to_string(status) : std::string(detail);
    if (status == CGE_INVALID_ARGUMENT || status == CGE_NOT_FOUND) throw std::invalid_argument(message);
    throw std::runtime_error(message);
}

EngineJson EngineOutput::Read(cge_status status) const {
    Check(status);
    if (!result_) throw std::runtime_error("CatgirlGraphEngine returned no result");
    return EngineJson::parse(EngineText(cge_v1_buffer_view(result_)));
}

EngineCatalog::EngineCatalog(std::string_view manifest, std::string_view graph, std::string_view rules) {
    cge_catalog* catalog = nullptr;
    EngineOutput output;
    const auto status = cge_v1_catalog_open(EngineInput(manifest), EngineInput(graph), EngineInput(rules),
                                             &catalog, output.Error());
    catalog_.reset(catalog, cge_v1_catalog_release);
    output.Check(status);
    if (!catalog_) throw std::runtime_error("CatgirlGraphEngine returned no catalog");
}

EngineCatalog EngineCatalog::FromGraph(const std::filesystem::path& path) {
    return FromGraphJson(ReadEngineInput(path));
}

EngineCatalog EngineCatalog::FromGraphJson(std::string_view graph) { return {{}, graph, {}}; }

EngineCatalog EngineCatalog::FromScene(const std::filesystem::path& directory) {
    return {ReadEngineInput(directory / "manifest.json"), ReadEngineInput(directory / "graph.json"),
            ReadEngineInput(directory / "scene25.json")};
}

EngineJson EngineCatalog::ReadGraph(cge_graph_section section, uint64_t first, uint64_t count) const {
    EngineOutput output;
    const auto status = cge_v1_graph_read(Get(), section, first, count, output.Result(), output.Error());
    return output.Read(status);
}

EngineJson EngineCatalog::Scene(cge_scene_operation operation, std::string_view input, std::string_view request) const {
    EngineOutput output;
    const auto status = cge_v1_scene_execute(Get(), operation, EngineInput(input), EngineInput(request),
                                             output.Result(), output.Error());
    return output.Read(status);
}

Vertex EngineVertex(const Graph& graph, const EngineJson& id) {
    return id.is_null() ? NoConstraintVertex : graph.ids.at(id.get_ref<const std::string&>());
}

ConstraintScope ReadEngineScope(const Graph& graph, const EngineJson& row) {
    return {EngineVertex(graph, row.at("axis")), EngineVertex(graph, row.at("slot"))};
}

std::optional<ConstraintReason> ReadEngineReason(const Graph& graph, const EngineJson& row) {
    if (row.is_null()) return {};
    const auto role = ReadEngineEnum<RuleRole>(row.at("role"), {
        {RuleRoleName(RuleRole::Required), RuleRole::Required},
        {RuleRoleName(RuleRole::Applicability), RuleRole::Applicability},
        {RuleRoleName(RuleRole::DefaultValue), RuleRole::DefaultValue},
        {RuleRoleName(RuleRole::Structural), RuleRole::Structural},
        {RuleRoleName(RuleRole::Association), RuleRole::Association},
    });
    std::vector<Vertex> values;
    for (const auto& id : row.at("values")) values.push_back(EngineVertex(graph, id));
    return ConstraintReason{role, EngineVertex(graph, row.at("declaration")), std::move(values), row.at("explanation")};
}

EngineJson WriteEngineScope(const Graph& graph, ConstraintScope scope) {
    EngineJson row = {{"axis", graph.At(scope.axis).id}};
    if (scope.slot != NoConstraintVertex) row["slot"] = graph.At(scope.slot).id;
    return row;
}
}  // namespace explorer
