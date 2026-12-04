#include "Layout.hpp"
#include "Navigation.hpp"
#include "Semantic.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void EqualPositions(const std::vector<explorer::Placement>& left,
                    const std::vector<explorer::Placement>& right) {
    Require(left.size() == right.size(), "Layout coverage changed");
    for (std::size_t i = 0; i < left.size(); ++i) {
        Require(left[i].position == right[i].position && left[i].volume.low == right[i].volume.low &&
                left[i].volume.high == right[i].volume.high && left[i].radius == right[i].radius,
                "Deterministic position, volume or radius changed");
    }
}

void VerifyRetainedVolumes(const explorer::Graph& previous, const explorer::Graph& expanded,
                           const std::vector<explorer::Placement>& current) {
    using explorer::Vertex;
    const auto reference = explorer::Arrange(previous);
    explorer::ValidateLayout(previous, reference);
    std::vector<bool> changedChildren(previous.nodes.size());
    const auto layoutChildren = [](const explorer::Graph& graph, const auto& children) {
        return std::ranges::count_if(children, [&](Vertex child) { return !graph.layoutAnnotationLeaves.contains(child); });
    };
    for (Vertex original = 0; original < previous.nodes.size(); ++original) {
        const auto& old = previous.At(original);
        const auto currentVertex = expanded.ids.at(old.id);
        const auto& now = expanded.At(currentVertex);
        changedChildren[original] = layoutChildren(previous, old.children) != layoutChildren(expanded, now.children) ||
            std::ranges::any_of(old.children, [&](Vertex child) {
                return expanded.At(expanded.ids.at(previous.At(child).id)).parent != currentVertex;
            });
    }
    std::size_t fixed = 0, moved = 0;
    for (Vertex original = 0; original < previous.nodes.size(); ++original) {
        const auto& old = reference[original];
        const auto& now = current[expanded.ids.at(previous.At(original).id)];
        if (old.position == now.position && old.volume.low == now.volume.low && old.volume.high == now.volume.high) {
            ++fixed;
            continue;
        }
        bool locallyExpanded = false;
        for (auto parent = previous.At(original).parent; parent && !locallyExpanded; parent = previous.At(*parent).parent) {
            locallyExpanded = changedChildren[*parent];
        }
        Require(locallyExpanded, "Expansion moved a vertex outside the affected subtrees");
        ++moved;
    }
    std::cout << fixed << " previous placements retained exactly; " << moved << " adjusted within expanded subtrees.\n";
}
}

int main(int argc, char** argv) {
    try {
        Require(argc == 4 || argc == 5, "Expected graph, map, dataset digest and optional previous graph");
        auto graph = explorer::Graph::Load(argv[1]);
        Require(!graph.nodes.empty() && graph.edges.size() >= graph.nodes.size() - 1 && !graph.dimensions.empty(),
                "The dataset must contain a connected hierarchy and dimensions");
        Require(graph.RelationRole("contains") == "Structural reference" &&
                graph.RelationRole("co-occurrence") == "Optional association",
                "The graph projection lost the engine's relation roles");
        const auto semantic = explorer::SemanticMap::Load(graph, argv[2], argv[3]);
        const auto hair = graph.ids.at("catalog#/k:vars/k:hairDyeColor");
        const auto colors = graph.ids.at("catalog#/k:lists/k:colors");
        Require(!semantic.Macros().empty() && semantic.IsSharedDomain(colors) && semantic.Anchor(hair)->domain == colors &&
                semantic.Anchor(hair)->options == semantic.Anchor(colors)->options, "Semantic anchors or shared identities changed");
        explorer::SemanticBrowser browser;
        browser.Apply(semantic, graph, {explorer::ActionKind::Select, hair});
        browser.Apply(semantic, graph, {explorer::ActionKind::Select, colors});
        browser.Apply(semantic, graph, {explorer::ActionKind::Back});
        Require(browser.View().node == hair, "Semantic history did not restore the axis");
        const auto layout = explorer::Arrange(graph);
        explorer::ValidateLayout(graph, layout);
        EqualPositions(layout, explorer::Arrange(graph));
        if (argc == 5) VerifyRetainedVolumes(explorer::Graph::Load(argv[4]), graph, layout);

        using explorer::ActionKind;
        const auto beige = graph.ids.at("catalog#/k:lists/k:colors/id:beige");
        const auto catalogRoot = graph.ids.at("catalog#");
        const auto prefabRoot = graph.ids.at("prefabs#");
        explorer::SemanticBrowser recursive;
        explorer::Navigation camera;
        camera.Focus(layout[prefabRoot]);
        recursive.Apply(semantic, graph, {ActionKind::Select, prefabRoot}, &camera);
        recursive.Apply(semantic, graph, {ActionKind::ToggleBranch, colors});
        recursive.Apply(semantic, graph, {ActionKind::ToggleBranch, catalogRoot});
        const auto& hierarchy = recursive.Hierarchy();
        const auto sourcePose = camera.Pose();
        Require(hierarchy.Representative(beige) == catalogRoot && !hierarchy.Visible(beige),
                "Nested fold did not select the outer visible representative");
        recursive.Apply(semantic, graph, {ActionKind::Select, beige}, &camera, "authored-test-id");
        Require(hierarchy.Visible(beige) && recursive.View().node == beige && hierarchy.Visible(hair) &&
                !hierarchy.Collapsed(colors), "Reveal duplicated the shared option or missed a folded ancestor");
        camera.Focus(layout[beige]);
        recursive.Apply(semantic, graph, {ActionKind::ToggleBranch, prefabRoot});
        const auto restored = recursive.Apply(semantic, graph, {ActionKind::Back}, &camera);
        Require(restored == "authored-test-id" && recursive.View().node == prefabRoot && camera.Pose() == sourcePose &&
                hierarchy.Collapsed(catalogRoot) && hierarchy.Collapsed(colors) && hierarchy.Collapsed(prefabRoot),
                "Back did not restore the navigation context or reverted an unrelated fold");

        recursive.Apply(semantic, graph, {ActionKind::Select, beige}, &camera);
        recursive.Apply(semantic, graph, {ActionKind::ToggleBranch, catalogRoot});
        recursive.Apply(semantic, graph, {ActionKind::ToggleBranch, catalogRoot});
        recursive.Apply(semantic, graph, {ActionKind::Back}, &camera);
        Require(!hierarchy.Collapsed(catalogRoot) && hierarchy.Representative(beige) == colors,
                "Back overwrote a deliberate change to a revealed branch");

        const auto catalog = graph.ids.at("catalog#/k:vars/k:hairColor");
        const auto prefab = graph.ids.at("prefabs#/k:prefabs/id:patinha");
        graph.AddRelation({prefab, catalog, "test-cross-domain", "validation-only", -3.25});
        Require(graph.edges.back().from == prefab && graph.edges.back().to == catalog &&
                graph.edges.back().weight == -3.25 && graph.edges.back().type == "test-cross-domain",
                "Weighted cross-domain edge was not preserved");
        EqualPositions(layout, explorer::Arrange(graph));
        explorer::Selection selection;
        selection.Choose(prefab);
        selection.Parent(graph);
        Require(selection.Current() == graph.At(prefab).parent, "Parent selection failed");
        selection.Child(graph);
        Require(selection.Current() == graph.At(*graph.At(prefab).parent).children.front(),
                "Child selection failed");
        EqualPositions(layout, explorer::Arrange(graph));

        explorer::Graph deep;
        constexpr std::size_t levels = 128;
        deep.nodes.resize(levels);
        for (std::size_t i = 1; i < levels; ++i) {
            deep.nodes[i - 1].children.push_back(i);
            deep.nodes[i].parent = i - 1;
            deep.nodes[i].depth = i;
        }
        const auto deepLayout = explorer::Arrange(deep);
        explorer::ValidateLayout(deep, deepLayout);
        Require(deepLayout.front().aggregation == levels - 1 && deepLayout.back().aggregation == 0,
                "Recursive aggregation was truncated");

        std::cout << "Dataset, deterministic layout, nested volumes, cross-domain weight and selection passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
