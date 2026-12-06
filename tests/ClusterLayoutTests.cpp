#include "ClusterLayout.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace explorer;
using Json = nlohmann::json;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Fixture {
    Graph graph;
    std::vector<Placement> positions;

    Fixture(double offset, bool both = true) {
        graph.nodes.resize(both ? 4 : 3);
        graph.nodes[0].children = both ? std::vector<Vertex>{1, 3} : std::vector<Vertex>{1};
        graph.nodes[1].parent = 0;
        graph.nodes[1].children = {2};
        graph.nodes[2].parent = 1;
        if (both) graph.nodes[3].parent = 0;
        const std::array ids{"root", "a", "child", "b"};
        for (Vertex vertex = 0; vertex < graph.nodes.size(); ++vertex) {
            graph.nodes[vertex].id = ids[vertex];
            graph.ids.emplace(ids[vertex], vertex);
        }
        const auto marker = [&](pxVec3 center, double envelope, pxVec3 position) {
            const ClusterSphere sphere{center, envelope};
            positions.push_back({position, sphere.Bounds(), 1.0, 0, sphere});
        };
        marker({0, 0, 0}, 19, {0, 0, 0});
        marker({-12, 0, 0}, offset + 1, {-12, 0, 0});
        marker({-12 - offset, 0, 0}, 1, {-12 - offset, 0, 0});
        if (both) marker({12, 0, 0}, 1, {12, 0, 0});
    }
};

Json Read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return Json::parse(file);
}

void Write(const std::filesystem::path& path, const Json& value) {
    std::ofstream(path, std::ios::binary) << value.dump();
}

void CheckPairs(const Fixture& fixture) {
    const auto& points = fixture.positions;
    for (Vertex i = 0; i < points.size(); ++i) {
        for (Vertex j = i + 1; j < points.size(); ++j) {
            const auto& a = points[i];
            const auto& b = points[j];
            Require(glm::length(a.position - b.position) > a.radius + b.radius, "Double marker penetration");
            Require(glm::length(pxVec3(pxVec3f(a.position)) - pxVec3(pxVec3f(b.position))) >
                    double(float(a.radius)) + double(float(b.radius)), "GPU marker penetration");
        }
    }
}

void Validate(const std::filesystem::path& path) {
    Fixture sparse(4.0);
    ClusterLayout initial(sparse.graph, sparse.positions, path);
    initial.Save();
    Require(!std::filesystem::exists(path), "Automatic view wrote a preference");
    Require(initial.ScaleBy(1, 0.6), "Could not contract the sparse source");
    Require(initial.Translate(3, {0, 0, 8}), "Could not move the second source");
    initial.Save();
    Require(Read(path)["clusters"]["a"]["scale"] == 0.6, "Original preference was changed");
    const auto second = Read(path)["clusters"]["b"];

    Fixture dense(2.08, false);
    ClusterLayout expanded(dense.graph, dense.positions, path);
    const auto saved = Read(path)["clusters"];
    const auto floor = saved["a"]["scale"].get<double>();
    Require(std::abs(floor * 2.08 - 2.010001) < 1e-9, "Denser catalog did not recover exactly to its clearance floor");
    Require(saved["b"] == second, "Absent source lost its saved placement");
    Require(!expanded.ScaleBy(1, 0.01), "Spacing fell below the new floor");
    Require(expanded.Translate(1, {50, 0, 0}), "Could not move up to the root obstacle");
    Require(dense.positions[1].cluster.center.x < -1.0, "Swept move passed through the root");
    CheckPairs(dense);
    Require(expanded.ResetPresent() == std::vector<Vertex>{1}, "Reset all included an absent source");
    expanded.Save();
    Require(Read(path)["clusters"] == Json{{"b", second}}, "Reset all removed an absent preference");

    auto preferences = Read(path);
    preferences["clusters"]["a"] = {{"center", {12, 0, 8}}, {"scale", 1.4}};
    Write(path, preferences);
    Fixture conflict(4.0);
    ClusterLayout repaired(conflict.graph, conflict.positions, path);
    const auto correction = glm::length(conflict.positions[3].cluster.center - pxVec3(12, 0, 8));
    Require(std::abs(correction - 8.01) < 0.0001, "Saved collision was not repaired at near contact");
    Require(Read(path)["clusters"]["a"]["scale"] == 1.4, "Collision repair changed saved expansion");
    CheckPairs(conflict);

    preferences["clusters"]["a"] = {{"center", {12, 0, 0}}, {"scale", 1}};
    preferences["clusters"]["b"] = {{"center", {-12, 0, 0}}, {"scale", 1}};
    Write(path, preferences);
    Fixture swapped(4.0);
    ClusterLayout swap(swapped.graph, swapped.positions, path);
    Require(!swap.Reset(1), "One-cluster reset penetrated an occupied slot");
    Require(swap.ResetPresent().size() == 2, "Reset all did not resolve swapped slots");
    swap.Save();
    Require(Read(path)["clusters"].empty(), "Reset all did not clear both present sources");
    Require(swapped.positions[1].position == pxVec3(-12, 0, 0), "Reset changed original positions");

    auto malformed = path;
    malformed += ".invalid";
    std::ofstream(malformed, std::ios::binary) << "{truncated";
    Fixture invalid(4.0);
    ClusterLayout ignored(invalid.graph, invalid.positions, malformed);
    Require(invalid.positions[1].position == pxVec3(-12, 0, 0), "Malformed file changed automatic geometry");
    Require(ignored.Translate(1, {-9000, 0, 0}), "Could not edit in memory after malformed input");
    Require(invalid.positions[1].cluster.center.x == -4096.0, "Translation did not stop at the editable limit");
    CheckPairs(invalid);
    ignored.Save();
    std::ifstream stream(malformed, std::ios::binary);
    Require(std::string(std::istreambuf_iterator<char>(stream), {}) == "{truncated", "Malformed file was overwritten");

    Fixture reopened(4.0);
    ClusterLayout current(reopened.graph, reopened.positions, path);
    Write(path, preferences);
    Require(current.Translate(1, {-1, 0, 0}), "Concurrent writer test could not edit");
    current.Save();
    Require(Read(path) == preferences, "An external write was overwritten");
}
}  // namespace

int main() {
    try {
        const auto name = "cluster-layout-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto directory = std::filesystem::absolute(name);
        std::filesystem::create_directory(directory);
        Validate(directory / "layout.json");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
