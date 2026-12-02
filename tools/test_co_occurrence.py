"""Focused regressions for prefab observations outside the current snapshot."""

import json
from pathlib import Path
import unittest

from normalize import GraphBuilder, SOURCES
from topology import prefab_co_occurrences, project_relations


class PrefabObservations(unittest.TestCase):
    def setUp(self):
        source = Path("data/source")
        self.documents = {name: json.loads((source / f"{name}.json").read_bytes()) for name in SOURCES}

    def edges(self, *defaults):
        category = self.documents["prefabs"]["categories"][0]
        self.documents["prefabs"]["prefabs"] = [{"id": f"test-{i}", "category": category, "defaults": fields}
                                                for i, fields in enumerate(defaults)]
        graph = GraphBuilder(self.documents)
        for name, document in self.documents.items():
            graph.add_document(name, document)
        first_declaration = len(graph.edges)
        graph.add_declared_relations()
        projections = project_relations(graph.index, graph.dimensions, graph.edges[first_declaration:], graph.edge_keys)
        return {(a, b): proof["coOccurrence"] for a, b, _, _, proof, _ in prefab_co_occurrences(
            graph.index, graph.dimensions, self.documents["outfits"], projections)}

    def test_repeated_prefabs_and_shared_axes_keep_one_edge(self):
        result = self.edges({"camera": "knees", "hairDyeColor": "beige", "accentColor": "beige"},
                            {"camera": "knees", "accentColor": "beige"})
        self.assertEqual(len(result), 1)
        (a, _), observation = next(iter(result.items()))
        self.assertEqual(a, "catalog#/k:lists/k:colors/id:beige")
        self.assertEqual(observation["frequency"], 2)
        self.assertEqual(sorted(len(c["prefabs"]) for c in observation["contexts"]), [1, 2])

    def test_restricted_outfit_needs_the_explicit_matching_theme(self):
        result = self.edges({"camera": "knees", "outfit": "theme-idol"},
                            {"camera": "knees", "outfit": "theme-idol", "theme": "gothic"},
                            {"camera": "knees", "outfit": "theme-idol", "theme": "idol"})
        outfits = [obs for (_, b), obs in result.items() if b.endswith("/id:theme-idol")]
        self.assertEqual(len(outfits), 2)
        for observation in outfits:
            self.assertEqual(observation["frequency"], 1)
            self.assertEqual(observation["contexts"][0]["prefabs"], ["prefabs#/k:prefabs/id:test-2"])
            self.assertTrue(observation["contexts"][0]["requiredTheme"].endswith("/id:idol"))

    def test_indirect_ambiguous_and_missing_defaults_supply_no_evidence(self):
        self.documents["catalog"]["vars"]["camera"]["options"].extend(
            [{"id": "ambiguous-test", "pt": "A"}, {"id": "ambiguous-test", "pt": "B"}])
        result = self.edges({"camera": "@camera", "gaze": "viewer"},
                            {"camera": "ambiguous-test", "gaze": "viewer"},
                            {"camera": "missing-test", "gaze": "viewer"},
                            {"camera": "full"}, {"gaze": "viewer"})
        self.assertEqual(result, {})


if __name__ == "__main__":
    unittest.main()
