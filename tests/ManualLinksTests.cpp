#include "ManualLinks.hpp"
#include "Semantic.hpp"
#include "RelationView.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace explorer;
using Json = nlohmann::json;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string Read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot read test overlay");
    return {std::istreambuf_iterator<char>(file), {}};
}

void Write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    if (!file) throw std::runtime_error("Cannot write test fixture");
}
}

int main(int argc, char** argv) {
    try {
        Require(argc == 4 || argc == 6, "Expected dataset, map and hash, with optional prior dataset and hash");
        const auto graph = Graph::Load(argv[1]);
        const auto map = SemanticMap::Load(graph, argv[2], argv[3]);
        const std::string digest = argv[3];
        const auto hair = graph.ids.at("catalog#/k:vars/k:hairDyeColor");
        const auto colors = graph.ids.at("catalog#/k:lists/k:colors");
        const auto beige = graph.ids.at("catalog#/k:lists/k:colors/id:beige");
        const auto fromId = graph.At(beige).id;
        const std::string species = "catalog#/k:vars/k:species";
        const auto to = graph.ids.at(species);
        Require(map.Anchor(hair)->options.front() == beige && map.Anchor(colors)->options.front() == beige,
                "Two selection contexts diverged from the canonical shared option");

        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::temp_directory_path() /
            ("catgirl-overlay-test-" + std::to_string(now) + ".json");
        if (argc == 6) {
            const auto previous = Graph::Load(argv[4]);
            const std::string noteId = "catalog#/k:notes/i:11";
            const auto historicalNote = previous.ids.at(noteId);
            const auto retainedNote = graph.ids.at(noteId);
            Require(previous.At(historicalNote).value == graph.At(retainedNote).value,
                    "A retained note ID points to different content");
            auto migrationPath = path;
            migrationPath += ".migration";
            auto original = LinkOverlay::Open(migrationPath, argv[5], previous);
            const auto link = original.Create({noteId, species, "TEST FIXTURE: note endpoint", "", LinkDirection::Directed});
            Require(original.Save(), "Could not save the historical overlay fixture");
            const auto bytes = Read(migrationPath);
            auto current = LinkOverlay::Open(migrationPath, digest, graph);
            const auto* loaded = current.Find(link);
            Require(current.Writable() && current.DifferentRevision() && current.UnresolvedCount() == 0 &&
                    loaded && loaded->datasetSha256 == argv[5] && current.Resolve(loaded->fields).from == retainedNote &&
                    Read(migrationPath) == bytes, "Opening the cumulative revision changed the historical overlay");
            std::filesystem::remove(migrationPath);
            migrationPath += ".lock";
            std::filesystem::remove(migrationPath);
            std::cout << "Historical note overlay resolved to the same vertex ID and content.\n";
        }
        auto overlay = LinkOverlay::Open(path, digest, graph);
        Require(overlay.Writable() && overlay.Links().empty() && !std::filesystem::exists(path), "Opening a new overlay wrote a file");
        const auto id = overlay.Create({fromId, species, "TEST FIXTURE: cross-domain", "", LinkDirection::Directed});
        Require(overlay.Pending() && overlay.Save(), "Could not atomically create a test link");
        const auto created = *overlay.Find(id);
        auto competing = LinkOverlay::Open(path, digest, graph);
        const auto editedFields = LinkFields{fromId, species, "TEST FIXTURE: edited", "Anotação de teste", LinkDirection::Undirected};
        overlay.Edit(id, editedFields);
        Require(overlay.Save(), "Could not edit the overlay");
        auto reopened = LinkOverlay::Open(path, digest, graph);
        const auto* edited = reopened.Find(id);
        Require(reopened.Writable() && reopened.Links().size() == 1 && edited && edited->createdAt == created.createdAt &&
                edited->updatedAt >= created.updatedAt && edited->fields.title == editedFields.title &&
                edited->fields.note == editedFields.note && edited->fields.direction == LinkDirection::Undirected,
                "Stable identity, fields or single-record undirected semantics failed after reopen");
        Require(reopened.Resolve(edited->fields).from == beige && reopened.Resolve(edited->fields).to == to,
                "Canonical endpoints did not resolve");

        auto legacyPath = path;
        legacyPath += ".legacy";
        auto legacy = Json::parse(Read(path));
        legacy["schema"] = "catgirl.manual-links/1";
        auto& oldRecord = legacy["links"][0];
        oldRecord["title"] = oldRecord.at("description");
        oldRecord.erase("description");
        oldRecord["type"] = "manual-link";
        Write(legacyPath, legacy.dump());
        auto upgraded = LinkOverlay::Open(legacyPath, digest, graph);
        const auto* oldLink = upgraded.Find(id);
        Require(oldLink && oldLink->fields.kind == RelationKind::Association &&
                !oldLink->fields.intensity && oldLink->createdAt == created.createdAt,
                "Legacy association migration changed identity or supplied a score");
        auto changed = oldLink->fields;
        changed.kind = RelationKind::Similar;
        changed.intensity = 0.0;
        upgraded.Edit(id, changed);
        Require(upgraded.Save(), "Could not save migrated overlay as version 2");
        const auto saved = Json::parse(Read(legacyPath));
        Require(saved.at("schema") == "catgirl.manual-links/2" && saved.at("links")[0].at("id") == id &&
                saved.at("links")[0].at("intensity") == 0.0, "Version 2 lost the distinction between zero and no intensity");

        auto diagnostics = path;
        diagnostics += ".diagnostics";
        auto assertions = LinkOverlay::Open(diagnostics, digest, graph);
        assertions.Create({fromId, species, "Positive", "", LinkDirection::Directed, RelationKind::Compatible, 0.8});
        assertions.Create({species, fromId, "Opposite direction", "", LinkDirection::Directed, RelationKind::Incompatible, {}});
        Require(assertions.ContradictedCount() == 0, "Two disjoint directional scopes were treated as contradictory");
        assertions.Create({species, fromId, "Both directions", "", LinkDirection::Undirected, RelationKind::Incompatible, 0.2});
        Require(assertions.ContradictedCount() == 2 && assertions.Links().size() == 3 &&
                !assertions.Contradicted(1) && assertions.Incident(beige).size() == 3 && assertions.Save(),
                "Conflict detection dropped records, broadened scope or lost an endpoint");
        bool rejected = false;
        try {
            assertions.Create({fromId, species, "Out of range", "", LinkDirection::Directed, RelationKind::Similar, 1.01});
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        Require(rejected && assertions.Links().size() == 3, "Invalid intensity altered the overlay");
        RelationQuery query;
        query.origin = LinkFilter::Authored;
        query.direction = DirectionFilter::Undirected;
        query.intensity = IntensityFilter::Low;
        query.type = "incompatible";
        query.region = map.RegionAt(to);
        query.depth = 2;
        auto neighbors = Explore(graph, map, assertions, beige, query, 12);
        Require(neighbors.edges.size() == 1 && neighbors.vertices == std::vector<Vertex>{to} &&
                !neighbors.truncated && neighbors.edges.front().intensity == 0.2,
                "Typed neighborhood ignored a filter or repeated the undirected edge");
        Require(IncidentRelations(graph, map, &assertions, beige, query) == neighbors.edges,
                "Incident selection lost the filtered manual relation");
        auto denseGraph = graph;
        constexpr std::size_t degree = 800;
        for (Vertex other = 0; other < degree; ++other)
            denseGraph.AddRelation({beige, other, "test-incident", {}, 1.0, {}});
        denseGraph.AddRelation({to, hair, "test-incident", {}, 1.0, {}});
        RelationQuery localQuery;
        localQuery.type = "test-incident";
        Require(IncidentRelations(denseGraph, map, nullptr, beige, localQuery).size() == degree,
                "Incident selection applied an overview budget or followed an unrelated endpoint");

        assertions.Create({fromId, species, "Required pair", "", LinkDirection::Directed, RelationKind::Requires, {}});
        Require(assertions.ContradictedCount() == 3 && assertions.Contradicted(3),
                "An incompatible assertion did not flag an overlapping dependency");

        auto orphanDiagnostics = diagnostics;
        orphanDiagnostics += ".orphan";
        auto orphanDocument = Json::parse(Read(diagnostics));
        for (auto& row : orphanDocument.at("links")) {
            for (const auto key : {"from", "to"}) {
                if (row.at(key) == fromId) row[key] = "missing#/authored-endpoint";
            }
        }
        Write(orphanDiagnostics, orphanDocument.dump());
        auto orphanAssertions = LinkOverlay::Open(orphanDiagnostics, digest, graph);
        Require(orphanAssertions.Writable() && orphanAssertions.Links().size() == 3 &&
                orphanAssertions.UnresolvedCount() == 3 && orphanAssertions.ContradictedCount() == 0 &&
                orphanAssertions.Incident(to).size() == 3,
                "Unresolved assertions participated in diagnostics or lost their resolved endpoint");
        const auto orphanSource = orphanAssertions.Links()[0];
        const auto orphanTarget = orphanAssertions.Links()[1];
        const auto rejectEndpoints = [&](auto edit) {
            try { edit(); }
            catch (const std::invalid_argument& error) {
                return std::string_view(error.what()) == "Select an existing canonical vertex for each endpoint";
            }
            return false;
        };
        Require(rejectEndpoints([&] { orphanAssertions.Create(orphanSource.fields); }),
                "Creating a link accepted a missing endpoint");
        for (const auto& savedLink : {orphanSource, orphanTarget}) {
            auto sameSide = savedLink.fields;
            sameSide.note = "Retained in its original direction";
            orphanAssertions.Edit(savedLink.id, sameSide);
            std::swap(sameSide.from, sameSide.to);
            Require(rejectEndpoints([&] { orphanAssertions.Edit(savedLink.id, sameSide); }),
                    "An unresolved endpoint moved to the opposite side");
        }
        auto replacement = orphanSource.fields;
        replacement.from = "missing#/another-endpoint";
        Require(rejectEndpoints([&] { orphanAssertions.Edit(orphanSource.id, replacement); }),
                "A new unresolved endpoint replaced the stored one");
        replacement.from = fromId;
        orphanAssertions.Edit(orphanSource.id, replacement);
        Require(rejectEndpoints([&] { orphanAssertions.Edit(orphanSource.id, orphanSource.fields); }) &&
                orphanAssertions.UnresolvedCount() == 2,
                "Repairing an orphan left its old endpoint authorized");

        // A conflicting writer must preserve the new disk revision and its own pending changes.
        const auto current = Read(path);
        competing.Edit(id, {fromId, species, "TEST FIXTURE: conflicting pending changes", ""});
        Require(!competing.Save() && competing.Pending() && !competing.Error().empty() &&
                !competing.RecoveryPath().empty() && Read(path) == current, "Concurrent save clobbered the overlay or lost pending data");
        auto recovered = LinkOverlay::Open(competing.RecoveryPath(), digest, graph);
        Require(recovered.Find(id) && recovered.Find(id)->fields.title == "TEST FIXTURE: conflicting pending changes",
                "Recovery copy could not recover the pending changes");
        competing.DiscardPending();

        const auto partner = reopened.Create({species, fromId, "TEST FIXTURE: return link", ""});
        Require(reopened.Save() && reopened.Links().size() == 2, "An authored cycle was forbidden");
        reopened.Remove(partner);
        Require(reopened.Save(), "Unable to remove the test reverse link");

        // Simulate a graph revision in which one exact endpoint no longer exists.
        auto revisedGraph = graph;
        revisedGraph.ids.erase(fromId);
        const std::string revisedDigest(64, 'b');
        auto revised = LinkOverlay::Open(path, revisedDigest, revisedGraph);
        Require(revised.Writable() && revised.DifferentRevision() && revised.UnresolvedCount() == 1 &&
                revised.Find(id)->fields.from == fromId && !revised.Resolve(revised.Find(id)->fields).from,
                "Unresolved endpoint was remapped or dropped on a new dataset");
        revised.Edit(id, {fromId, species, "TEST FIXTURE: retained unresolved ID", "", LinkDirection::Undirected});
        Require(revised.Save() && revised.UnresolvedCount() == 1 &&
                revised.Find(id)->datasetSha256 == digest, "Re-saving altered the recorded authorship revision or orphan");
        revised.Remove(id);
        Require(revised.Save(), "Could not persist removal");
        auto empty = LinkOverlay::Open(path, revisedDigest, revisedGraph);
        Require(empty.Writable() && empty.Links().empty(), "Deletion did not persist across reopen");

        auto brokenPath = path;
        brokenPath += ".invalid";
        Write(brokenPath, "{ malformed");
        auto broken = LinkOverlay::Open(brokenPath, digest, graph);
        Require(!broken.Writable() && !broken.Error().empty() && !broken.Save() && Read(brokenPath) == "{ malformed",
                "Invalid overlay was silently replaced");
        auto duplicatedPath = path;
        duplicatedPath += ".duplicates";
        auto duplicated = Json::parse(current);
        const auto entry = duplicated.at("links").at(0);
        duplicated["links"].push_back(entry);
        Write(duplicatedPath, duplicated.dump());
        Require(!LinkOverlay::Open(duplicatedPath, digest, graph).Writable(), "Duplicate stable IDs were accepted");
        auto duplicatePropertyPath = path;
        duplicatePropertyPath += ".keys";
        Write(duplicatePropertyPath, R"({"schema":"catgirl.manual-links/1","schema":"catgirl.manual-links/1","datasetSha256":")" +
                                     digest + R"(","links":[]})");
        Require(!LinkOverlay::Open(duplicatePropertyPath, digest, graph).Writable(), "Duplicate JSON properties were accepted");
        for (const auto& fixture : {path, brokenPath, duplicatedPath, duplicatePropertyPath, legacyPath, diagnostics, orphanDiagnostics}) {
            std::filesystem::remove(fixture);
        }
        for (auto lock : {path, legacyPath, diagnostics}) {
            lock += ".lock";
            std::filesystem::remove(lock);
        }
        std::cout << "Stable create/edit/reopen/remove, canonical shared option, cycles, invalid overlays, "
                     "revision orphans, typed scope and filters, v1 migration, atomic conflict protection, and recovery passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
