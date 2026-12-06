#include "AnchorRouting.hpp"
#include "Semantic.hpp"

#include <iostream>
#include <stdexcept>

namespace {
using namespace explorer;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void Run() {
    Graph graph;
    graph.nodes.resize(7);
    graph.nodes[0].children = {1, 3, 5};
    for (const auto group : graph.nodes[0].children) {
        graph.nodes[group].parent = graph.root;
        graph.nodes[group].children = {group + 1};
        graph.nodes[group + 1].parent = group;
    }
    std::vector<Placement> placements(graph.nodes.size());
    placements[1].cluster = {{-7, 0, 0}, 2};
    placements[3].cluster = {{7, 0, 0}, 2};
    placements[5].cluster = {{0, 0, 0}, 1.7};
    placements[2].position = {-7, 1.2, 0};
    placements[4].position = {7, 1.2, 0};

    AnchorRouting router(graph, placements);
    const auto around = router.Resolve(2, 4).value();
    Check(around.exit == AnchorRef{1, AnchorPole::PositiveY} &&
          around.entry == AnchorRef{3, AnchorPole::PositiveY}, "The shortest clear corridor should pass above the obstacle");
    Check(around.ownerCrossings == 0 && around.thirdCrossings == 0, "A clear corridor was recorded as intersecting a sphere");
    const auto reversed = router.Resolve(4, 2).value();
    Check(around.exit == reversed.entry && around.entry == reversed.exit, "Reversing endpoints changed the pole pair");
    Check(router.Point(around.exit).position == pxVec3(-7, 2, 0) && router.Points().size() == 18,
          "There should be six world poles per source");
    Check(!router.Resolve(1, 2) && !router.Resolve(0, 4), "Internal or root relations received anchors");

    router.BeginUsage();
    router.Count(2, 4);
    router.Count(1, 2);
    Check(router.Point(around.exit).connections == 1 && router.Point(around.entry).connections == 1 &&
          router.Usage().routes == 1, "Usage did not count the cross-source relation exactly once");
    const SceneHierarchy open;
    Check(!router.Refresh(open), "An unchanged view invalidated routing");
    placements[5].cluster.center = {0, 7, 0};
    Check(router.Refresh(open), "Moving a third group did not invalidate the corridor");
    const auto direct = router.Resolve(2, 4).value();
    Check(direct.exit.pole == AnchorPole::PositiveX && direct.entry.pole == AnchorPole::NegativeX,
          "The route did not shorten after its blocker moved");
    placements[1].cluster = {{-8, 0, 1}, 2.8};
    placements[2].position = {-8, 1.4, 1};
    Check(router.Refresh(open), "Translation and spacing did not move the envelope poles");
    Check(glm::length(router.Point({1, AnchorPole::NegativeZ}).position - pxVec3(-8, 0, -1.8)) < 1e-9,
          "The translated pole did not use the current radius or world orientation");

    placements[5].cluster = {{0, 0, 0}, 4};
    Check(router.Refresh(open), "A second obstacle edit did not invalidate the corridor");
    const auto blocked = router.Resolve(2, 4).value();
    Check(blocked.ownerCrossings == 0 && blocked.thirdCrossings == 1,
          "An unavoidable third-group crossing must be explicit");

    SceneHierarchy folded;
    folded.Toggle(graph, graph.root);
    Check(router.Refresh(folded) && !router.Resolve(2, 4), "Hidden groups kept their corridors");
    router.BeginUsage();
    Check(router.Usage().routes == 0 && router.Point(around.exit).connections == 0,
          "Inactive poles retained their occupancy");
    folded.Toggle(graph, graph.root);
    Check(router.Refresh(folded) && router.Resolve(2, 4) == blocked, "Reopening changed a deterministic route");
}
}  // namespace

int main() try {
    Run();
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
