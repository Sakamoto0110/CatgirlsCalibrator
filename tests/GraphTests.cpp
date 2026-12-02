#include "Layout.hpp"
#include "Navigation.hpp"
#include "Semantic.hpp"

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
}

int main(int argc, char** argv) {
    try {
        Require(argc == 4, "Expected graph, map and dataset digest");
        auto graph = explorer::Graph::Load(argv[1]);
        Require(graph.nodes.size() == 4429 && graph.edges.size() == 5722 && graph.dimensions.size() == 70,
                "Initial dataset coverage or cardinality changed");
        const auto semantic = explorer::SemanticMap::Load(graph, argv[2], argv[3]);
        const auto hair = graph.ids.at("catalog#/k:vars/k:hairDyeColor");
        const auto colors = graph.ids.at("catalog#/k:lists/k:colors");
        Require(semantic.Macros().size() == 8 && semantic.IsSharedDomain(colors) && semantic.Anchor(hair)->domain == colors &&
                semantic.Anchor(hair)->options == semantic.Anchor(colors)->options, "Semantic anchors or shared identities changed");
        explorer::SemanticBrowser browser;
        browser.Apply(semantic, graph, {explorer::ActionKind::Select, hair});
        browser.Apply(semantic, graph, {explorer::ActionKind::Select, colors});
        browser.Apply(semantic, graph, {explorer::ActionKind::Back});
        Require(browser.View().node == hair, "Semantic history did not restore the axis");
        const auto layout = explorer::Arrange(graph);
        explorer::ValidateLayout(graph, layout);
        EqualPositions(layout, explorer::Arrange(graph));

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
