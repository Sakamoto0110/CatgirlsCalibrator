#include "Semantic.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

namespace explorer {
namespace {
using Json = nlohmann::ordered_json;

std::string GroupLabel(std::string key) {
    static const std::unordered_map<std::string, std::string> labels{
        {"species", "Species"}, {"face", "Face"}, {"feline_traits", "Feline traits"}, {"body", "Body"},
        {"color", "Color"}, {"shape", "Shape"}, {"finish", "Finish"},
        {"pose_variation", "Pose variation"}, {"expression", "Expression"}, {"pose_preset", "Pose presets"},
        {"scene", "Scene"}, {"camera", "Camera"}, {"rendering", "Rendering"},
        {"theme", "Theme"}, {"theme_detail", "Theme details"}, {"accent", "Accents"}, {"accessories", "Accessories"},
        {"outfit_preset", "Outfit presets"}, {"dress", "Dress"}, {"underlayer", "Underlayers"}, {"upper", "Upper body"},
        {"outer", "Outerwear"}, {"lower", "Lower body"}, {"legwear", "Legwear"}, {"footwear", "Footwear"}, {"layout", "Layout"},
        {"color_pattern", "Color and pattern"}, {"wear_position", "Wear position"}, {"details", "Details"},
        {"length", "Length"}, {"construction", "Construction"}, {"colors", "Colors"}, {"patterns", "Patterns"}};
    return labels.at(key);
}

Placement PointPlacement(pxVec3 point, double radius) {
    return {point, {point - pxVec3(radius), point + pxVec3(radius)}, radius, 0};
}

std::size_t StableHash(std::string_view text) {
    std::size_t hash = 2166136261U;
    for (const auto byte : text) hash = (hash ^ static_cast<unsigned char>(byte)) * 16777619U;
    return hash;
}
}

SemanticMap SemanticMap::Load(const Graph& graph, const std::filesystem::path& file, std::string_view datasetHash) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot open the semantic map: " + file.string());
    const auto document = Json::parse(stream);
    if (document.at("schema") != "catgirl.proposed-macro-overlay/1" ||
        document.at("generated_revision").at("dataset_sha256").get<std::string>() != datasetHash ||
        document.at("generated_revision").at("edges") != graph.edges.size()) {
        throw std::runtime_error("The semantic map does not bind the loaded dataset");
    }

    SemanticMap result;
    std::unordered_map<Vertex, std::pair<std::size_t, std::size_t>> memberships;
    std::unordered_set<std::string> macroKeys;
    for (const auto& macro : document.at("macros")) {
        const auto index = result.macros_.size();
        if (index >= 8 || !macroKeys.insert(macro.at("id")).second) throw std::runtime_error("Invalid macro region");
        const pxVec3 center{(static_cast<double>(index % 4) - 1.5) * 30.5, index < 4 ? 15.0 : -15.0, 0.0};
        const pxVec3 half{13.6, 10.9, 3.7};
        SemanticMacro region{macro.at("id"), macro.at("label"), {}, {center, {center - half, center + half}, 2, 0}};
        std::size_t count = 0;
        for (const auto& entry : macro.at("subdomains").items()) {
            auto& group = region.groups.emplace_back(SemanticGroup{entry.key(), GroupLabel(entry.key()), {}});
            for (const auto& id : entry.value()) {
                const auto vertex = graph.ids.at(id.get<std::string>());
                if (!memberships.emplace(vertex, std::pair(index, region.groups.size() - 1)).second) {
                    throw std::runtime_error("A macro anchor is classified more than once");
                }
                group.anchors.push_back(vertex);
                ++count;
            }
        }
        if (count != macro.at("definition_anchor_count") || region.groups.empty()) {
            throw std::runtime_error("Invalid macro member count");
        }
        result.macros_.push_back(std::move(region));
    }

    std::unordered_set<Vertex> axes;
    for (const auto& item : document.at("anchors")) {
        const auto vertex = graph.ids.at(item.at("vertex").get<std::string>());
        const auto domain = graph.ids.at(item.at("option_domain_vertex").get<std::string>());
        const auto [macro, group] = memberships.at(vertex);
        const auto& node = graph.At(vertex);
        if (item.at("source") != node.source + ".json" || item.at("pointer") != node.pointer ||
            item.at("macro") != result.macros_[macro].key ||
            item.at("subdomain") != result.macros_[macro].groups[group].key) {
            throw std::runtime_error("Semantic anchor disagrees with its graph identity");
        }
        SemanticAnchor anchor{macro, group, vertex, domain, item.at("label"), {}};
        if (item.at("is_registered_axis").get<bool>()) {
            const auto& axis = graph.dimensions.at(item.at("normalizer_axis_index").get<std::size_t>());
            if (axis.axis != vertex || item.at("normalizer_axis_name") != axis.name || !axes.insert(vertex).second) {
                throw std::runtime_error("Semantic anchor disagrees with its registered axis");
            }
            anchor.options = axis.choices;
        } else {
            if (vertex != domain ||
                (node.id != "catalog#/k:lists/k:colors" && node.id != "catalog#/k:lists/k:patterns")) {
                throw std::runtime_error("Unexpected canonical shared domain");
            }
            anchor.options = node.children;
        }
        const auto& domainChildren = graph.At(domain).children;
        if (anchor.options.size() != item.at("declared_option_count") ||
            std::ranges::any_of(anchor.options, [&](Vertex option) {
                return std::ranges::find(domainChildren, option) == domainChildren.end();
            }) || !result.anchors_.emplace(vertex, std::move(anchor)).second) {
            throw std::runtime_error("Invalid semantic choice domain");
        }
    }
    if (result.macros_.size() != 8 || memberships.size() != 72 ||
        result.anchors_.size() != memberships.size() || axes.size() != graph.dimensions.size()) {
        throw std::runtime_error("Incomplete semantic map");
    }

    result.places_.resize(graph.nodes.size());
    for (const auto& region : result.macros_) {
        std::size_t ordinal = 0;
        for (const auto& group : region.groups) {
            for (const auto vertex : group.anchors) {
                const auto col = static_cast<double>(ordinal % 5);
                const auto row = static_cast<double>(ordinal / 5);
                const auto point = region.placement.position + pxVec3{-9.2 + 4.6 * col, 4.0 - 3.0 * row, 1.5 + 0.6 * (ordinal % 3)};
                result.places_[vertex] = PointPlacement(point, 0.69);
                ++ordinal;
            }
        }
    }
    for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
        if (result.Anchor(vertex)) continue;
        auto parent = graph.At(vertex).parent;
        while (parent && !result.Anchor(*parent)) parent = graph.At(*parent).parent;
        const auto hash = StableHash(graph.At(vertex).id);
        const auto center = parent ? result.Place(*parent).position : pxVec3{0.0, -30.0, 1.5};
        result.places_[vertex] = PointPlacement(center + pxVec3{
            (static_cast<double>(hash % 13) - 6.0) * 0.18,
            -1.4 - static_cast<double>((hash / 13) % 5) * 0.15, 1.8 + 0.22 * (hash % 7)}, 0.51);
    }
    return result;
}

const SemanticAnchor* SemanticMap::Anchor(Vertex vertex) const {
    const auto position = anchors_.find(vertex);
    return position == anchors_.end() ? nullptr : &position->second;
}

void SemanticBrowser::Apply(const SemanticMap& map, const Graph& graph, Action action) {
    if (action.kind == ActionKind::Back) {
        if (!history_.empty()) {
            view_ = history_.back();
            history_.pop_back();
            scroll_ = 0;
        }
        return;
    }

    auto next = view_;
    switch (action.kind) {
    case ActionKind::Overview: next = {}; break;
    case ActionKind::Macro:
        (void)map.Macros().at(action.index);
        next = {};
        next.macro = action.index;
        break;
    case ActionKind::Group:
        (void)map.Macros().at(next.macro).groups.at(action.index);
        next.group = action.index;
        next.node = next.axis = next.relation = NoItem;
        break;
    case ActionKind::Raw:
        next = {};
        next.node = graph.root;
        break;
    case ActionKind::Select:
        (void)graph.At(action.index);
        next.node = action.index;
        next.relation = NoItem;
        if (const auto* anchor = map.Anchor(next.node)) {
            next.axis = anchor->vertex;
            next.macro = anchor->macro;
            next.group = anchor->group;
        }
        break;
    case ActionKind::Relation:
        (void)graph.edges.at(action.index);
        next.relation = action.index;
        break;
    case ActionKind::Back:
    case ActionKind::Focus:
        return;
    }
    if (next == view_) return;
    if (history_.size() == 128) history_.erase(history_.begin());
    history_.push_back(view_);
    view_ = next;
    scroll_ = 0;
}

void SemanticBrowser::ScrollBy(int delta, int maximum) {
    scroll_ = std::clamp(scroll_ + delta, 0, maximum);
}
}  // namespace explorer
