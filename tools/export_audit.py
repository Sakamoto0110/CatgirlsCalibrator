"""Serialize and verify the existing Catgirls Calibrator snapshot for review."""

import argparse
from collections import Counter, defaultdict
from datetime import datetime, timezone
from hashlib import sha256
import json
from pathlib import Path
import platform
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SOURCE_NAMES = ("catalog", "outfits", "prefabs")
SCOPED_CONDITIONS = {
    "allows-value", "covers-slot", "exposes-slot", "fixed", "includes-slot", "main-slot",
    "removes-property", "requires-theme", "selects-modesty", "template-condition", "uses-property",
}
HISTORICAL = {"nodes": 4429, "edges": 5697, "dimensions": 70, "additionalEdges": 1269}
AXIS_ORDER = (
    "catalog-variable", "outfit-mode-selector", "outfit-property-definition",
    "outfit-slot-piece-selector", "prefab-selector",
)


def check(condition, message):
    if not condition:
        raise ValueError(message)


def hash_bytes(data):
    return sha256(data).hexdigest()


def json_payload(value):
    return (json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode("utf-8")


def git(*args):
    return subprocess.check_output(("git", *args), cwd=ROOT).decode("utf-8").strip()


def repository_state():
    entries = subprocess.check_output(("git", "status", "--porcelain=v1", "-z", "--untracked-files=all"), cwd=ROOT).decode("utf-8").split("\0")
    tracked = []
    while entries and entries[0]:
        row = entries.pop(0)
        status, path = row[:2], row[3:]
        prior = entries.pop(0) if any(flag in status for flag in "RC") else None
        row = {"status": status, "path": path}
        if prior is not None:
            row["priorPath"] = prior
        tracked.append(row)
    relevant = (
        "tools/normalize.py", "data/", "evidence/dataset-validation.json",
        "evidence/sources.json", "docs/data-contract.md", "src/Graph/Graph.cpp", "src/Graph/Graph.hpp",
    )
    return {
        "commit": git("rev-parse", "HEAD"),
        "branch": git("rev-parse", "--abbrev-ref", "HEAD"),
        "localChanges": tracked,
        "relevantUncommittedChanges": [
            row for row in tracked if any(
                row.get(field, "").startswith(relevant) for field in ("path", "priorPath"))
        ],
    }


def pointer_parts(pointer):
    if pointer == "":
        return ()
    check(pointer.startswith("/"), "Invalid JSON Pointer")
    return tuple(part.replace("~1", "/").replace("~0", "~") for part in pointer[1:].split("/"))


def pointer_value(document, pointer):
    for part in pointer_parts(pointer):
        document = document[int(part)] if isinstance(document, list) else document[part]
    return document


def origin(node):
    return {"file": node["source"] + ".json", "jsonPointer": node["pointer"]}


def below(pointer, ancestor):
    return pointer == ancestor or pointer.startswith(ancestor + "/")


def axis_details(dimension, by_id, by_pointer, edges, documents):
    axis = by_id[dimension["vertex"]]
    source, pointer = axis["source"], axis["pointer"]
    parts = pointer_parts(pointer)
    declaration_pointer = None
    property_name = None
    if source == "catalog" and len(parts) == 2 and parts[0] == "vars":
        category = "catalog-variable"
        rule = "One dimension for each entry of catalog.json /vars."
        variable = pointer_value(documents[source], pointer)
        if isinstance(variable["options"], str):
            declaration_pointer = pointer + "/options"
        else:
            domain = by_pointer[source, pointer + "/options"]
    elif source == "outfits" and pointer == "/modes":
        category = "outfit-mode-selector"
        rule = "One dimension for the complete outfits.json /modes array."
        domain = axis
    elif source == "outfits" and len(parts) == 2 and parts[0] == "props":
        category = "outfit-property-definition"
        rule = "One dimension for each global definition in outfits.json /props."
        property_name = parts[1]
        if "list" in pointer_value(documents[source], pointer):
            declaration_pointer = pointer + "/list"
        else:
            domain = by_pointer[source, pointer + "/options"]
    elif source == "outfits" and len(parts) == 2 and parts[0] == "slots":
        category = "outfit-slot-piece-selector"
        rule = "One dimension for the pieces of each entry in outfits.json /slots."
        domain = by_pointer[source, pointer + "/pieces"]
    else:
        check(source == "prefabs" and pointer == "/prefabs", f"Unrecognized axis {dimension['name']}")
        category = "prefab-selector"
        rule = "One dimension for the complete prefabs.json /prefabs array."
        domain = axis

    shared = None
    if declaration_pointer is not None:
        declaration = by_pointer[source, declaration_pointer]
        shared_rows = [(i, e) for i, e in enumerate(edges)
                       if e["from"] == declaration["id"] and e["type"] == "uses-list"]
        check(len(shared_rows) == 1, "Expected one stored shared-list relation")
        edge_index, relation = shared_rows[0]
        domain = by_id[relation["to"]]
        shared = {
            "declaredListName": relation["qualifier"],
            "declarationVertex": declaration["id"],
            "declaration": origin(declaration),
            "edgeIndex": edge_index,
        }

    choice_ids = {item["vertex"] for item in dimension["choices"]}
    authored_fields = []
    if category == "catalog-variable":
        for name in ("multi", "picker", "identity"):
            node = by_pointer.get((source, pointer + "/" + name))
            if node is not None:
                authored_fields.append({"field": name, "vertex": node["id"], **origin(node)})
        for item in dimension["choices"]:
            option = by_id[item["vertex"]]
            slot = by_pointer.get((option["source"], option["pointer"] + "/slot"))
            if slot is not None:
                authored_fields.append({"field": "option-slot", "vertex": slot["id"], **origin(slot)})

    related = []
    for index, edge in enumerate(edges):
        if edge["type"] == "contains":
            continue
        proof = edge.get("provenance")
        if proof:
            contexts = proof.get("coOccurrence", {}).get("contexts", ())
            if (edge["from"] == axis["id"] or edge["to"] == axis["id"] or proof.get("scope") == axis["id"] or
                    any(axis["id"] in (row["fromAxis"], row["toAxis"]) for row in contexts)):
                related.append(index)
            continue
        declaration = by_id[edge["from"]]
        declaration_path = pointer_parts(declaration["pointer"])
        override = property_name is not None and declaration["source"] == "outfits" and (
            (len(declaration_path) >= 4 and declaration_path[0] == "slots" and
             declaration_path[2:4] == ("props", property_name)) or
            (len(declaration_path) >= 6 and declaration_path[0] == "slots" and
             declaration_path[2] == "pieces" and declaration_path[4:6] == ("props", property_name))
        )
        if (declaration["source"] == source and below(declaration["pointer"], pointer)) or (
            edge["to"] == axis["id"] or
            (shared is None and edge["to"] in choice_ids) or override
        ):
            related.append(index)

    return {
        **dimension,
        "auditDerived": {
            "category": category,
            "axisOrigin": origin(axis),
            "axisNodeKind": axis["kind"],
            "inclusionRule": rule,
            "optionDomain": {"vertex": domain["id"], **origin(domain), "sharedList": shared},
            "relatedEdgeIndices": related,
            "conditionEvidence": {
                "conditionRelatedEdgeIndices": [i for i in related if edges[i]["type"] in SCOPED_CONDITIONS],
                "authoredFieldLocations": authored_fields,
            },
        },
    }


def duplicate_array_ids(document):
    paths_by_id = defaultdict(set)
    repeated = []
    pending = [("", document)]
    while pending:
        pointer, value = pending.pop()
        if isinstance(value, list):
            ids = Counter(item["id"] for item in value if isinstance(item, dict)
                          and isinstance(item.get("id"), str))
            for name in ids:
                paths_by_id[name].add(pointer)
            repeated.extend({"jsonPointer": pointer, "sourceId": name, "occurrences": count}
                            for name, count in ids.items() if count > 1)
            pending.extend((f"{pointer}/{i}", item) for i, item in enumerate(value))
        elif isinstance(value, dict):
            for key, item in value.items():
                encoded = key.replace("~", "~0").replace("/", "~1")
                pending.append((f"{pointer}/{encoded}", item))
    return {
        "sameArrayRepeats": sorted(repeated, key=lambda row: (row["jsonPointer"], row["sourceId"])),
        "distinctIdsUsedInMultipleArraysWithinFile": sum(len(paths) > 1 for paths in paths_by_id.values()),
    }


def table(header, rows):
    return "\n".join([
        "| " + " | ".join(header) + " |",
        "| " + " | ".join("---" for _ in header) + " |",
        *("| " + " | ".join(str(value) for value in row) + " |" for row in rows),
    ])


def validate_graph(snapshot, nodes, edges, dimensions, by_id, documents):
    check(len(nodes) == len(by_id), "Non-unique graph node IDs")
    check(snapshot["root"] in by_id, "Missing root")
    children = defaultdict(list)
    parents = Counter()
    edge_identity = set()
    for e in edges:
        check(e["from"] in by_id and e["to"] in by_id, "An edge has an orphan endpoint")
        key = (e["from"], e["to"], e["type"], e["qualifier"])
        check(key not in edge_identity, "Duplicate normalizer edge identity")
        edge_identity.add(key)
        if e["type"] == "contains":
            parents[e["to"]] += 1
            children[e["from"]].append(e["to"])
    visited = set()
    pending = [snapshot["root"]]
    check(not parents[pending[0]], "Root has a hierarchy parent")
    while pending:
        parent_id = pending.pop()
        check(parent_id not in visited, "Cycle or duplicate hierarchy path")
        visited.add(parent_id)
        for child_id in children[parent_id]:
            check(parents[child_id] == 1 and by_id[child_id]["depth"] == by_id[parent_id]["depth"] + 1,
                  "Invalid hierarchy parent or depth")
            pending.append(child_id)
    check(visited == set(by_id), "Hierarchy is disconnected")

    for node in nodes:
        if node["source"]:
            original = pointer_value(documents[node["source"]], node["pointer"])
            check("value" not in node if isinstance(original, (dict, list))
                  else "value" in node and type(node["value"]) is type(original) and node["value"] == original,
                  "Source pointer or scalar data does not match the original")
    check(len({d["vertex"] for d in dimensions}) == len(dimensions) and
          len({d["name"] for d in dimensions}) == len(dimensions), "Duplicate axis identity")
    for dimension in dimensions:
        check(dimension["vertex"] in by_id, "Missing axis")
        check(dimension["declaredChoiceCount"] == len(dimension["choices"]), "Invalid axis choice count")
        check(dimension["enumeratedCardinality"] == len(set(c["sourceId"] for c in dimension["choices"])),
              "Invalid axis cardinality")
        domain = dimension["auditDerived"]["optionDomain"]["vertex"]
        for item in dimension["choices"]:
            node = by_id[item["vertex"]]
            check(parents[node["id"]] == 1 and node["id"] in children[domain], "Choice is outside its option domain")
            check(node["sourceId"] == item["sourceId"] if node["type"] == "object"
                  else node["value"] == item["sourceId"], "Choice source ID differs from its node")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New export directory")
    args = parser.parse_args()
    output = args.output.resolve()
    scratch = ROOT / "build" / "audit-regeneration"
    scratch.mkdir(parents=True, exist_ok=True)
    repository = repository_state()
    files_to_preserve = ("data/graph.json", "data/mapa_macros_grafo.json", "tools/normalize.py", "tools/topology.py")
    before = {path: (ROOT / path).read_bytes() for path in files_to_preserve}
    snapshot = json.loads(before["data/graph.json"])
    raw = {source: (ROOT / "data" / "source" / (source + ".json")).read_bytes() for source in SOURCE_NAMES}
    documents = {source: json.loads(content) for source, content in raw.items()}
    payload = {f"source/{source}.json": content for source, content in raw.items()}
    sources = []
    for source, content in raw.items():
        provenance = {"bytes": len(content), "sha256": hash_bytes(content)}
        check(snapshot["sources"][source] == provenance, f"Actual input bytes differ for {source}")
        sources.append({"projectPath": f"data/source/{source}.json", "archivePath": f"source/{source}.json",
                        **provenance, "authoredIdReuse": duplicate_array_ids(documents[source])})

    regenerated = scratch / "regenerated-graph.json"
    diagnostics_path = scratch / "regenerated-evidence.json"
    result = subprocess.run(
        [sys.executable, "-B", "tools/normalize.py", "--source", "data/source",
         "--output", str(regenerated), "--evidence", str(diagnostics_path)],
        cwd=ROOT, check=True, encoding="utf-8", capture_output=True,
    )
    reproduced = regenerated.read_bytes() == before["data/graph.json"]
    check(reproduced, "The graph differs from a clean normalization")
    regenerated_data = json.loads(regenerated.read_bytes())
    diagnostics = json.loads(diagnostics_path.read_bytes())
    matching_copies = []
    for path in ("out/Release-software/data/graph.json", "build/build/explorer/data/graph.json"):
        candidate = ROOT / path
        if candidate.is_file():
            content = candidate.read_bytes()
            matching_copies.append({"path": path, "bytes": len(content), "sha256": hash_bytes(content),
                                    "matchesExportedSnapshot": content == before["data/graph.json"]})
        else:
            matching_copies.append({"path": path, "available": False})

    nodes, edges = snapshot["vertices"], snapshot["edges"]
    by_id = {node["id"]: node for node in nodes}
    by_pointer = {(node["source"], node["pointer"]): node for node in nodes}
    check(len(by_pointer) == len(nodes), "Duplicate source provenance")
    dimensions = [axis_details(row, by_id, by_pointer, edges, documents) for row in snapshot["dimensions"]]
    validate_graph(snapshot, nodes, edges, dimensions, by_id, documents)

    kinds = dict(sorted(Counter(n["kind"] for n in nodes).items()))
    json_types = dict(sorted(Counter(n["type"] for n in nodes).items()))
    edge_types = dict(sorted(Counter(e["type"] for e in edges).items()))
    counts = {"nodes": len(nodes), "edges": len(edges), "dimensions": len(dimensions),
              "additionalEdges": len(edges) - edge_types.get("contains", 0)}
    delta = {key: counts[key] - HISTORICAL[key] for key in HISTORICAL}
    per_category = {}
    for category in AXIS_ORDER:
        rows = [d for d in dimensions if d["auditDerived"]["category"] == category]
        per_category[category] = {
            "dimensions": len(rows), "declaredChoiceCountSum": sum(d["declaredChoiceCount"] for d in rows),
            "enumeratedCardinalitySum": sum(d["enumeratedCardinality"] for d in rows),
            "usingSharedList": sum(d["auditDerived"]["optionDomain"]["sharedList"] is not None for d in rows),
        }
    check(sum(row["dimensions"] for row in per_category.values()) == len(dimensions), "Missing axis category")

    payload["nodes.json"] = json_payload(nodes)
    payload["edges.json"] = json_payload(edges)
    payload["dimensions.json"] = json_payload(dimensions)
    docs = (ROOT / "docs" / "normalization.template.md").read_text(encoding="utf-8")
    substitutions = {
        "__AXIS_TABLE__": table(("Dimension category", "Axes", "Declared choices", "Enumerated cardinalities", "Shared-list axes"),
                                ((name, *stats.values()) for name, stats in per_category.items())),
        "__EDGE_TABLE__": table(("Edge type", "Count"), edge_types.items()),
        "__HISTORICAL_TABLE__": table(("Measure", "Historical", "Exported", "Difference"),
                                      ((k, HISTORICAL[k], counts[k], delta[k]) for k in HISTORICAL)),
        "__NODE_TABLE__": table(("Node kind", "Count"), kinds.items()),
        "__ROOT__": snapshot["root"],
        "__COMMIT__": repository["commit"],
        "__NORMALIZER_SHA__": hash_bytes(before["tools/normalize.py"]),
        "__REGENERATION__": (
            "The regeneration was identical to the stored graph byte for byte. The diagnostics refer to this same graph."
            if reproduced else "The regeneration differed from the stored graph. The export retains the stored graph. "
                               "The manifest records both identities and the generated diagnostics separately."
        ),
        "__SAME_ARRAY__": str(sum(len(row["authoredIdReuse"]["sameArrayRepeats"]) for row in sources)),
        "__UNRESOLVED__": str(len(diagnostics["unresolvedReferences"])),
        "__AMBIGUOUS__": str(len(diagnostics["ambiguousReferences"])),
    }
    for item, value in substitutions.items():
        check(item in docs, f"Missing documentation section {item}")
        docs = docs.replace(item, value)
    payload["normalization.md"] = docs.encode("utf-8")

    timestamp = datetime.now(timezone.utc)
    manifest = {
        "exportFormat": "catgirl.graph.audit/1",
        "exportedAtUtc": timestamp.isoformat(timespec="seconds").replace("+00:00", "Z"),
        "project": {"name": "Catgirls Calibrator", **repository},
        "normalizer": {
            "path": "tools/normalize.py", "sha256": hash_bytes(before["tools/normalize.py"]),
            "projection": {"path": "tools/topology.py", "sha256": hash_bytes(before["tools/topology.py"])},
            "lastCommitAffectingPath": git("log", "-1", "--format=%H", "--", "tools/normalize.py"),
            "implementation": "Python standard library", "reproductionPythonVersion": platform.python_version(),
            "graphSchema": snapshot["contract"],
            "configuration": {"externalRulesFile": None, "rulesLocation": "embedded in tools/normalize.py",
                              "sourceArgument": "data/source", "sourceOrder": list(SOURCE_NAMES),
                              "otherArguments": "--output and --evidence point to temporary audit paths"},
        },
        "snapshot": {
            "projectPath": "data/graph.json", "rootVertexId": snapshot["root"],
            "bytes": len(before["data/graph.json"]), "sha256": hash_bytes(before["data/graph.json"]),
            "applicationCopies": matching_copies,
        },
        "inputs": sources,
        "semanticProjection": {
            "path": "mapa_macros_grafo.json",
            "sha256": hash_bytes(before["data/mapa_macros_grafo.json"]),
            "datasetSha256": hash_bytes(before["data/graph.json"]),
            "counts": json.loads(before["data/mapa_macros_grafo.json"])["counts"],
        },
        "counts": {
            **counts, "hierarchyEdges": edge_types.get("contains", 0),
            "derivedEdges": sum("provenance" in edge for edge in edges),
            "explicitSemanticEdges": sum(edge["type"] != "contains" and "provenance" not in edge for edge in edges),
            "coOccurrenceEdges": edge_types.get("co-occurrence", 0),
            "nodesByKind": kinds, "nodesByJsonType": json_types,
            "nodesBySource": dict(sorted(Counter(n["source"] or "(synthetic)" for n in nodes).items())),
            "edgesByType": edge_types, "dimensionsByCategory": per_category,
            "enumeratedCardinalitySum": sum(row["enumeratedCardinality"] for row in dimensions),
            "maximumEnumeratedAxisCardinality": max(row["enumeratedCardinality"] for row in dimensions),
            "maximumHierarchyDepth": max(node["depth"] for node in nodes),
        },
        "historicalComparison": {
            "reference": HISTORICAL, "currentMinusReference": delta,
            "finding": ("All four historical counts match the stored snapshot."
                        if not any(delta.values()) else
                        "The stored snapshot has a different count. The per-type and reproduction records above describe the current state."),
        },
        "edgeEncoding": {
            "hierarchyCriterion": "type == 'contains'", "additionalCriterion": "type != 'contains'",
            "direction": "ordered endpoints default to directed; co-occurrence is undirected and sorted by canonical ID",
            "weight": "the normalizer emits literal 1.0 for every edge",
            "declarationLocation": "join provenance.declarations for derived edges or from for explicit edges to nodes.json",
            "predicateField": None, "edgeIdField": None,
            "auditEdgeIndex": "Zero-based position in the exported edges array, derived for this snapshot only.",
        },
        "verification": {
            "storedArraysExportedInOrder": True,
            "graphNodeIdsUnique": True, "axisNamesAndVertexIdsUnique": True, "edgeEndpointsExist": True,
            "edgeDeduplicationKeysUnique": True, "hierarchyIsRootedAndConnected": True,
            "dimensionChoicesInCorrectDomain": True, "sourceHashesMatchSnapshotProvenance": True,
            "sourcePointersAndScalarValuesChecked": True,
            "normalizerReproduction": {
                "status": "identical" if reproduced else "different",
                "matchedStoredGraphByteForByte": reproduced,
                "regeneratedGraphSha256": hash_bytes(regenerated.read_bytes()),
                "regeneratedStatistics": regenerated_data["statistics"],
                "stdout": result.stdout.splitlines(),
                "unresolvedReferences": diagnostics["unresolvedReferences"],
                "ambiguousReferences": diagnostics["ambiguousReferences"],
            },
        },
        "limitations": [
            "No stored edge UUID, executable predicate, source span, token occurrence number, or weight provenance.",
            "Templates are inspected lexically. The graph does not represent effective outfit state or evaluate runtime template branches or inheritance.",
            "An audit-derived dimension category, pointer join or edge index is evidence navigation, not a newly normalized relation.",
            "The manifest excludes its own SHA-256 because an embedded digest of the same bytes would be self-referential.",
        ],
        "exportedFiles": [
            {"path": "manifest.json", "sha256": None, "reason": "Manifest self-digest omitted."},
            *({"path": path, "bytes": len(content), "sha256": hash_bytes(content)}
              for path, content in sorted(payload.items())),
        ],
    }
    payload["manifest.json"] = json_payload(manifest)
    check(repository_state() == repository, "Repository state changed during extraction")
    check(all((ROOT / path).read_bytes() == content for path, content in before.items()),
          "The graph or normalizer changed during extraction")
    for source, content in raw.items():
        check((ROOT / "data" / "source" / (source + ".json")).read_bytes() == content,
              f"Input changed while exporting {source}")

    output.mkdir(parents=True)
    for path, content in payload.items():
        target = output / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)
    print(json.dumps({"export": str(output), "manifestSha256": hash_bytes(payload["manifest.json"]),
                      "datasetSha256": manifest["snapshot"]["sha256"], "commit": repository["commit"],
                      "counts": counts, "delta": delta}, ensure_ascii=False))


if __name__ == "__main__":
    main()
