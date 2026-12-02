"""Verify the revision walkthrough, source preservation and captured scale samples."""

from hashlib import sha256
from pathlib import Path
import argparse
import csv
import json
import math
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BASE_COMMIT = "e48b090"
OPTION = "synthetic#/k:definitions/k:material/k:options/id:"
AXIS = "synthetic#/k:definitions/k:material"
SHARED = "synthetic#/k:definitions/k:shared"
BEIGE = "catalog#/k:lists/k:colors/id:beige"
FIT = "synthetic#/k:families/k:fit"
INPUTS = ("data/graph.json", "data/mapa_macros_grafo.json", "data/source/catalog.json",
          "data/source/outfits.json", "data/source/prefabs.json")
REVISIONS = ("v1", "v2", "v3")
SCALES = ("baseline", "scale-small", "scale-medium", "scale-large")


def read(path):
    return json.loads(path.read_bytes())


def require(condition, explanation):
    if not condition:
        raise ValueError(explanation)


def check_legacy_positions(graph, state):
    mapping = read(ROOT / "data/mapa_macros_grafo.json")
    anchors = {}
    for region_index, region in enumerate(mapping["macros"]):
        center = ((region_index % 4 - 1.5) * 30.5, 15.0 if region_index < 4 else -15.0)
        vertices = (vertex for group in region["subdomains"].values() for vertex in group)
        for ordinal, vertex in enumerate(vertices):
            anchors[vertex] = (center[0] - 9.2 + 4.6 * (ordinal % 5),
                               center[1] + 4.0 - 3.0 * (ordinal // 5),
                               1.5 + 0.6 * (ordinal % 3))
    parents = {edge["to"]:edge["from"] for edge in graph["edges"] if edge["type"] == "contains"}
    for node in graph["vertices"]:
        vertex = node["id"]
        if vertex in anchors:
            expected = anchors[vertex]
        else:
            owner = parents.get(vertex)
            while owner is not None and owner not in anchors:
                owner = parents.get(owner)
            center = anchors.get(owner, (0.0, -30.0, 1.5))
            stable = 2166136261
            for byte in vertex.encode():
                stable = ((stable ^ byte) * 16777619) % (2**64)
            shift = ((stable % 13 - 6.0) * 0.18, -1.4 - (stable // 13 % 5) * 0.15, 1.8 + 0.22 * (stable % 7))
            expected = tuple(a + b for a,b in zip(center,shift,strict=True))
        position = state["entities"][vertex]["position"]
        require(all(math.isclose(a,b,rel_tol=0,abs_tol=1e-9) for a,b in zip(position,expected,strict=True)),
                f"Initial ledger relocated a legacy position: {vertex}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixtures", type=Path)
    parser.add_argument("results", type=Path)
    args = parser.parse_args()

    preserved = {}
    for path in INPUTS:
        data = (ROOT / path).read_bytes()
        baseline = subprocess.check_output(("git", "show", f"{BASE_COMMIT}:{path}"), cwd=ROOT)
        require(data == baseline, f"Authoritative input changed: {path}")
        preserved[path] = sha256(data).hexdigest()

    before = read(ROOT / "data/graph.json")
    check_legacy_positions(before, read(args.results/"baseline/catalog-state.json"))
    initial = read(args.fixtures / "v1/graph.json")
    v2 = read(args.fixtures / "v2/graph.json")
    v3 = read(args.fixtures / "v3/graph.json")
    key = lambda edge: (edge["from"], edge["to"], edge["type"], edge["qualifier"], edge["weight"])
    require({key(edge) for edge in before["edges"]}.issubset(key(edge) for edge in initial["edges"]),
            "Synthetic extension did not preserve imported edges")
    rows = [{node["id"]: node for node in graph["vertices"]} for graph in (initial, v2, v3)]
    require(all(rows[0][node["id"]] == node for node in before["vertices"]), "Extension changed an existing vertex")
    require(all(graph["sources"][source] == record for graph in (initial, v2, v3)
                for source, record in before["sources"].items()), "Extension changed an authoritative source digest")
    require(OPTION + "option-00001" not in rows[1] and all(rows[0][OPTION+"option-00001"][field] == rows[2][OPTION+"option-00001"][field]
                for field in ("id", "label", "sourceId")),
            "Removed option did not return with its canonical identity")
    require(rows[0][OPTION+"option-00003"]["pointer"] != rows[1][OPTION+"option-00003"]["pointer"],
            "Reordered option was not actually reordered")
    require(rows[0][OPTION+"option-00000"]["label"] != rows[1][OPTION+"option-00000"]["label"],
            "Stable semantic edit missing from the fixture")
    require(OPTION+"appended" in rows[1] and FIT in rows[1], "Fixture additions are absent")
    shared = next(axis for axis in v2["dimensions"] if axis["vertex"] == SHARED)
    require(any(option["vertex"] == BEIGE for option in shared["choices"]) and BEIGE in rows[1],
            "A canonical color was copied or replaced by a non-canonical vertex")

    states = [read(args.results / stage / "catalog-state.json") for stage in REVISIONS]
    inventories = [state["entities"] for state in states]
    changes = [state["changes"] for state in states]
    require(OPTION+"option-00001" in changes[1]["removed"] and
            OPTION+"option-00001" in changes[2]["reinserted"] and
            OPTION+"option-00000" in changes[1]["modified"] and
            OPTION+"appended" in changes[1]["added"], "Revision ledger classification is incorrect")
    require(OPTION+"option-00003" not in changes[1]["modified"], "Reordering changed the option fingerprint")
    unchanged = {id for id, record in inventories[0].items() if inventories[1][id]["present"] and
                 record["classification"] == inventories[1][id]["classification"]}
    require(all(inventories[0][id]["position"] == inventories[1][id]["position"] for id in unchanged),
            "Existing layout moved during extension")
    require(inventories[0][OPTION+"option-00001"]["position"] == inventories[2][OPTION+"option-00001"]["position"],
            "Reinserted option lost its original position")
    require(all(states[0]["regions"][region] == states[1]["regions"][region] for region in states[0]["regions"]),
            "Reordered configuration relocated an existing region")

    reports = {stage:read(args.results/stage/"measurement.json") for stage in (*REVISIONS,*SCALES)}
    require(all(r["status"] == "passed" and r["neighborhood"]["stableCameraAndPositions"] for r in reports.values()),
            "Runtime did not prove stable selection and framing")
    require(len({r["executableSha256"] for r in reports.values()}) == 1, "Measurement used mixed builds")
    require(all("llvmpipe" in r["graphics"]["GL_RENDERER"] for r in reports.values()),"Runtime did not use llvmpipe")
    require([reports[stage]["authored"]["unresolved"] for stage in REVISIONS] == [0, 1, 0] and
            all(reports[stage]["authored"]["records"] == 6 and reports[stage]["authored"]["contradicted"] == 2
                for stage in REVISIONS), "Authored records, conflicts or absent endpoints changed")
    require(reports["v2"]["classification"]["macrodomains"] > reports["baseline"]["classification"]["macrodomains"] and
            reports["v2"]["imported"]["dimensions"] > reports["v1"]["imported"]["dimensions"] and
            reports["v2"]["imported"]["maximumHierarchyDepth"] > 500,
            "Runtime did not discover additional regions and dimensions")
    deep = next(link for link in read(args.fixtures/"fixture-links.json")["links"] if link["type"] == "requires")
    require(len(deep["to"]) > 4096 and deep["to"] in rows[1], "Deep relation fixture lost its endpoint")
    require("restricted-test" in reports["v2"]["classification"]["contentClasses"],
            "External content classification did not survive loading")
    require(len({tuple(r["framebuffer"]) for r in reports.values()}) == 1,
            "Scale measurements used different framebuffer sizes")
    with (args.results/"scale-metrics.csv").open("w",encoding="utf-8",newline="") as file:
        csv_writer = csv.writer(file)
        csv_writer.writerow(("dataset","vertices","edges","dimensions","macros","graph_load_ms","classify_and_diff_ms",
                             "rss_ready_mib","peak_rss_mib","frame_median_ms","frame_p95_ms","selection_median_ms","selection_p95_ms"))
        for stage in SCALES:
            r = reports[stage]
            sizes, load, ready, peak = r["imported"], r["loadMs"], r["memory"]["ready"], r["memory"]["neighborhood"]
            clip = lambda value:round(value,3)
            csv_writer.writerow((stage,sizes["vertices"],sizes["edges"],sizes["dimensions"],r["classification"]["macrodomains"],
                clip(load["graph"]),clip(load["classificationAndRevision"]),clip(ready["workingSetBytes"]/2**20),
                clip(peak["peakWorkingSetBytes"]/2**20),clip(r["frameTimeMs"]["median"]),clip(r["frameTimeMs"]["p95"]),
                clip(r["selectionToFrameMs"]["median"]),clip(r["selectionToFrameMs"]["p95"])))
    result = {"status":"passed", "sourceAndSnapshotSha256":preserved, "retainedPositions":len(unchanged),
              "reinsertedPositionEqual":True, "legacyInitialPositionsVerified":len(before["vertices"]), "recordedRevisionChanges":{stage:reports[stage]["revision"] for stage in REVISIONS},
              "authored":{stage:reports[stage]["authored"] for stage in REVISIONS}, "sharedOption":BEIGE,
              "deepEndpointLength":len(deep["to"]), "scaleCases":list(SCALES),
              "buildSha256":reports["v2"]["executableSha256"]}
    (args.results/"revision-validation.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(result,indent=2))


if __name__ == "__main__":
    main()
