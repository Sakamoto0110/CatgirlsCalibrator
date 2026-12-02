#!/usr/bin/env python3
"""Independently audit a Catgirl graph export using only Python's stdlib.

Reads exported JSON/Markdown as data. Never imports or executes export code.
Usage: python verificacao_estrutural.py EXPORT_DIR ORIGINAL_SOURCE_DIR --output result.json
"""

import argparse
from collections import Counter, defaultdict, deque
import hashlib
import json
from pathlib import Path
import sys


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def strict_object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError("Duplicate JSON object key: " + repr(key))
        obj[key] = value
    return obj


def read_json(path):
    return json.loads(path.read_bytes().decode("utf-8-sig"), object_pairs_hook=strict_object)


def canonical(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def pointer(parts):
    return "".join("/" + str(x).replace("~", "~0").replace("/", "~1") for x in parts)


def kind_of(value):
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, str):
        return "string"
    if isinstance(value, list):
        return "array"
    if isinstance(value, dict):
        return "object"
    return "number"


def walk(value, parts=()):
    yield parts, value
    children = value.items() if isinstance(value, dict) else enumerate(value) if isinstance(value, list) else ()
    for member, child in children:
        yield from walk(child, parts + (member,))


def semantic_kind(parts, value):
    if not parts:
        return "domain"
    if len(parts) == 1:
        return "subdomain"
    if len(parts) == 2 and parts[0] in {"vars", "props", "slots"}:
        return "parameter"
    if len(parts) == 2 and parts[0] in {"groups", "categories"}:
        return "category"
    if isinstance(parts[-1], int):
        return "value"
    if len(parts) == 2 and parts[0] in {"blocks", "modesty"} and isinstance(value, str):
        return "value"
    return "property"


def audit(export_dir, original_dir):
    errors, checks = [], []

    def check(name, passed, evidence=None):
        row = {"check": name, "passed": bool(passed)}
        if evidence is not None:
            row["evidence"] = evidence
        checks.append(row)
        if not passed:
            errors.append(row)

    m = read_json(export_dir / "manifest.json")
    nodes = read_json(export_dir / "nodes.json")
    edges = read_json(export_dir / "edges.json")
    dimensions = read_json(export_dir / "dimensions.json")
    sources = {name: read_json(export_dir / "source" / (name + ".json"))
               for name in ("catalog", "outfits", "prefabs")}

    declared_paths = {row["path"] for row in m["exportedFiles"]}
    actual_paths = {path.relative_to(export_dir).as_posix() for path in export_dir.rglob("*") if path.is_file()}
    check("Archive member set equals manifest", actual_paths == declared_paths,
          {"actual_members": sorted(actual_paths), "declared_members": sorted(declared_paths)})
    file_hashes = []
    for entry in m["exportedFiles"]:
        relative = Path(entry["path"])
        if relative.is_absolute() or ".." in relative.parts:
            raise ValueError("Unsafe manifest path: " + str(relative))
        raw = (export_dir / relative).read_bytes()
        sha = digest(raw)
        expected = entry.get("sha256")
        row = {"path": str(relative), "bytes": len(raw), "sha256": sha,
               "expected_sha256": expected, "hash_matches": sha == expected if expected else None}
        file_hashes.append(row)
        if expected is not None:
            check("SHA256 " + str(relative), sha == expected, row)
        if "bytes" in entry:
            check("Byte length " + str(relative), len(raw) == entry["bytes"],
                  {"observed": len(raw), "declared": entry["bytes"]})

    source_provenance = []
    for entry in m["inputs"]:
        filename = Path(entry["archivePath"]).name
        exported = (export_dir / entry["archivePath"]).read_bytes()
        independent = (original_dir / filename).read_bytes()
        row = {"file": filename, "bytes": len(exported), "sha256": digest(exported),
               "independent_original_sha256": digest(independent),
               "byte_identical_to_independent_original": exported == independent,
               "manifest_input_hash_matches": digest(exported) == entry["sha256"]}
        source_provenance.append(row)
        check("Independent original bytes " + filename, exported == independent, row)
        check("Input provenance " + filename,
              digest(exported) == entry["sha256"] and len(exported) == entry["bytes"], row)

    id_counts = Counter(node["id"] for node in nodes)
    duplicate_ids = {key: count for key, count in id_counts.items() if count > 1}
    check("Node IDs unique", not duplicate_ids, duplicate_ids)
    by_id = {node["id"]: node for node in nodes}
    root = m["snapshot"]["rootVertexId"]
    check("Synthetic root present", root in by_id and by_id[root]["type"] == "root", root)

    expected_values = {}
    expected_members = {}
    for source, doc in sources.items():
        for parts, value in walk(doc):
            expected_values[source, pointer(parts)] = (parts, value)
            expected_members[source, pointer(parts)] = source if not parts else parts[-1]
    source_nodes = [node for node in nodes if node["source"]]
    node_keys = [(node["source"], node["pointer"]) for node in source_nodes]
    check("Source pointer occurrences unique", len(node_keys) == len(set(node_keys)))
    check("All original JSON values represented exactly once", set(node_keys) == set(expected_values),
          {"source_values": len(expected_values), "source_nodes": len(source_nodes),
           "missing": sorted(set(expected_values) - set(node_keys)),
           "extra": sorted(set(node_keys) - set(expected_values))})
    by_location = {(node["source"], node["pointer"]): node for node in source_nodes}

    scalar_count, node_value_failures, metadata_failures = 0, [], []
    for node in source_nodes:
        key = (node["source"], node["pointer"])
        if key not in expected_values:
            continue
        parts, value = expected_values[key]
        expected_type = kind_of(value)
        if node["type"] != expected_type:
            node_value_failures.append({"node": node["id"], "field": "type", "expected": expected_type})
        if expected_type not in {"object", "array"}:
            scalar_count += 1
            if "value" not in node or canonical(node["value"]) != canonical(value):
                node_value_failures.append({"node": node["id"], "field": "value"})
        elif "value" in node:
            node_value_failures.append({"node": node["id"], "field": "unexpected_container_value"})
        expected_id = value.get("id", "") if isinstance(value, dict) else ""
        expected_group = value.get("group", value.get("category", "")) if isinstance(value, dict) else ""
        if not isinstance(expected_group, str):
            expected_group = ""
        fields = {"sourceId": expected_id, "group": expected_group,
                  "member": expected_members[key], "depth": len(parts) + 1,
                  "kind": semantic_kind(parts, value)}
        for field, expected in fields.items():
            if type(node.get(field)) is not type(expected) or node.get(field) != expected:
                metadata_failures.append({"node": node["id"], "field": field,
                                          "observed": node.get(field), "expected": expected})
    check("JSON types and scalar values equal originals", not node_value_failures,
          {"scalars_checked": scalar_count, "failures": node_value_failures})
    check("Node source metadata agrees with original traversal", not metadata_failures,
          {"nodes_checked": len(source_nodes), "failures": metadata_failures})

    edge_keys = Counter((edge["from"], edge["to"], edge["type"], edge["qualifier"]) for edge in edges)
    duplicates = [{"key": list(key), "count": count} for key, count in edge_keys.items() if count > 1]
    missing_endpoints = [{"index": i, "edge": edge} for i, edge in enumerate(edges)
                         if edge["from"] not in by_id or edge["to"] not in by_id]
    check("Edge deduplication keys unique", not duplicates, duplicates)
    check("Every edge endpoint exists", not missing_endpoints, missing_endpoints)
    core_fields = {"from", "to", "type", "qualifier", "weight"}
    check("Stored edge field schema", all(
        (set(edge) == core_fields | {"provenance", "direction"} and edge["direction"] == "undirected")
        if edge["type"] == "co-occurrence" else set(edge) in (core_fields, core_fields | {"provenance"})
        for edge in edges))
    derived_edges = [edge for edge in edges if "provenance" in edge]
    def valid_proof(edge):
        proof = edge["provenance"]
        extra = "coOccurrence" if edge["type"] == "co-occurrence" else "scope"
        return (edge["type"] != "contains" and isinstance(proof, dict) and
                set(proof) in ({"rule", "declarations"}, {"rule", "declarations", extra}) and
                isinstance(proof["rule"], str) and bool(proof["rule"]) and
                isinstance(proof["declarations"], list) and bool(proof["declarations"]) and
                all(isinstance(item, str) and item in by_id for item in proof["declarations"]) and
                len(set(proof["declarations"])) == len(proof["declarations"]) and
                ("scope" not in proof or isinstance(proof["scope"], str) and proof["scope"] in by_id))
    check("Derived declaration and scope IDs resolve", all(map(valid_proof, derived_edges)))
    check("All edge weights equal literal 1.0", all(type(edge["weight"]) is float and edge["weight"] == 1.0 for edge in edges))

    hierarchy = [edge for edge in edges if edge["type"] == "contains"]
    children, parents = defaultdict(list), defaultdict(list)
    for edge in hierarchy:
        children[edge["from"]].append(edge["to"])
        parents[edge["to"]].append(edge["from"])
    check("Hierarchy has V minus 1 edges", len(hierarchy) == len(nodes) - 1,
          {"vertices": len(nodes), "hierarchy_edges": len(hierarchy)})
    check("Root has no parent and every other vertex has one",
          not parents[root] and all(len(parents[node_id]) == 1 for node_id in by_id if node_id != root))
    reached, queue = set(), deque([root])
    while queue:
        current = queue.popleft()
        if current in reached:
            continue
        reached.add(current)
        queue.extend(children[current])
    check("Hierarchy connected from root", reached == set(by_id),
          {"reached": len(reached), "missing": sorted(set(by_id) - reached)})
    indegree = {node_id: len(parents[node_id]) for node_id in by_id}
    pending = deque(node_id for node_id, degree in indegree.items() if degree == 0)
    removed = 0
    while pending:
        current = pending.popleft()
        removed += 1
        for child in children[current]:
            indegree[child] -= 1
            if indegree[child] == 0:
                pending.append(child)
    check("Hierarchy acyclic", removed == len(nodes), {"topological_vertices": removed})
    expected_parent_edges = set()
    for (source, ptr), (parts, value) in expected_values.items():
        if (source, ptr) not in by_location:
            continue
        node_id = by_location[source, ptr]["id"]
        parent_id = root if not parts else by_location[source, pointer(parts[:-1])]["id"]
        expected_parent_edges.add((parent_id, node_id))
    actual_parent_edges = {(edge["from"], edge["to"]) for edge in hierarchy}
    check("Every hierarchy edge equals original direct containment", actual_parent_edges == expected_parent_edges,
          {"missing": sorted(expected_parent_edges - actual_parent_edges),
           "extra": sorted(actual_parent_edges - expected_parent_edges)})

    reconstruction, ordering_failures = [], []

    def reconstruct(node_id):
        node = by_id[node_id]
        kids = [by_id[child] for child in children[node_id]]
        if node["type"] == "object":
            keys = [child["member"] for child in kids]
            if len(keys) != len(set(keys)) or not all(isinstance(key, str) for key in keys):
                raise ValueError("Invalid reconstructed object members: " + node_id)
            expected = expected_values[node["source"], node["pointer"]][1]
            if keys != list(expected):
                ordering_failures.append(node_id)
            return {child["member"]: reconstruct(child["id"]) for child in kids}
        if node["type"] == "array":
            if [child["member"] for child in kids] != list(range(len(kids))):
                ordering_failures.append(node_id)
            ordered = sorted(kids, key=lambda child: child["member"])
            if [child["member"] for child in ordered] != list(range(len(ordered))):
                raise ValueError("Non-contiguous reconstructed array: " + node_id)
            return [reconstruct(child["id"]) for child in ordered]
        if kids:
            raise ValueError("Scalar node has children: " + node_id)
        return node["value"]

    if removed == len(nodes) and not missing_endpoints and not duplicate_ids:
        for source, original in sources.items():
            rebuilt = reconstruct(by_location[source, ""]["id"])
            equal = canonical(rebuilt) == canonical(original)
            row = {"source": source, "json_value_equal": equal,
                   "original_canonical_sha256": digest(canonical(original).encode("utf-8")),
                   "reconstructed_canonical_sha256": digest(canonical(rebuilt).encode("utf-8"))}
            reconstruction.append(row)
            check("Lossless JSON-value reconstruction " + source, equal, row)
        check("Original object member and array order preserved", not ordering_failures, ordering_failures)

    c, o, f = (sources[key] for key in ("catalog", "outfits", "prefabs"))
    axis_specs = []

    def axis(name, source, parts, category, domain_source, domain_parts, definition=None, shared=None):
        domain = expected_values[domain_source, pointer(domain_parts)][1]
        axis_specs.append({"name": name, "source": source, "parts": parts, "category": category,
                           "domain_source": domain_source, "domain_parts": domain_parts,
                           "domain": domain, "multiple": bool((definition or {}).get("multi", False)),
                           "customEntries": bool((definition or {}).get("picker", False)), "shared": shared})

    for key, definition in c["vars"].items():
        shared = definition["options"] if isinstance(definition["options"], str) else None
        dp = ("lists", shared) if shared else ("vars", key, "options")
        axis("catalog." + key, "catalog", ("vars", key), "catalog-variable", "catalog", dp, definition, shared)
    axis("outfits.mode", "outfits", ("modes",), "outfit-mode-selector", "outfits", ("modes",))
    for key, definition in o["props"].items():
        shared = definition.get("list")
        ds, dp = ("catalog", ("lists", shared)) if shared else ("outfits", ("props", key, "options"))
        axis("outfits.property." + key, "outfits", ("props", key), "outfit-property-definition", ds, dp, shared=shared)
    for key in o["slots"]:
        axis("outfits.slot." + key, "outfits", ("slots", key), "outfit-slot-piece-selector", "outfits", ("slots", key, "pieces"))
    axis("prefabs.selection", "prefabs", ("prefabs",), "prefab-selector", "prefabs", ("prefabs",))

    check("Axis names unique", len({d["name"] for d in dimensions}) == len(dimensions))
    check("Axis vertices unique", len({d["vertex"] for d in dimensions}) == len(dimensions))
    check("Dimension definitions and order match original source families",
          [row["name"] for row in dimensions] == [row["name"] for row in axis_specs])
    dimension_failures, dimensions_by_category, dimension_details = [], {}, []
    for exported, spec in zip(dimensions, axis_specs):
        expected_axis = by_location[spec["source"], pointer(spec["parts"])]
        expected_domain = by_location[spec["domain_source"], pointer(spec["domain_parts"])]
        choices = [{"vertex": by_location[spec["domain_source"], pointer(spec["domain_parts"] + (i,))]["id"],
                    "sourceId": value.get("id") if isinstance(value, dict) else value}
                   for i, value in enumerate(spec["domain"])]
        fields = {"name": spec["name"], "vertex": expected_axis["id"], "choices": choices,
                  "declaredChoiceCount": len(choices),
                  "enumeratedCardinality": len({canonical(choice["sourceId"]) for choice in choices}),
                  "multiple": spec["multiple"], "customEntries": spec["customEntries"]}
        for key, expected in fields.items():
            if canonical(exported[key]) != canonical(expected):
                dimension_failures.append({"axis": spec["name"], "field": key})
        derived = exported["auditDerived"]
        if derived["category"] != spec["category"] or derived["axisOrigin"] != {
                "file": spec["source"] + ".json", "jsonPointer": pointer(spec["parts"])}:
            dimension_failures.append({"axis": spec["name"], "field": "auditDerived.category/axisOrigin"})
        expected_domain_values = {"vertex": expected_domain["id"], "file": spec["domain_source"] + ".json",
                                  "jsonPointer": pointer(spec["domain_parts"])}
        if any(derived["optionDomain"][key] != value for key, value in expected_domain_values.items()):
            dimension_failures.append({"axis": spec["name"], "field": "auditDerived.optionDomain"})
        group = dimensions_by_category.setdefault(spec["category"], {
            "dimensions": 0, "declaredChoiceCountSum": 0, "enumeratedCardinalitySum": 0, "usingSharedList": 0})
        group["dimensions"] += 1
        group["declaredChoiceCountSum"] += fields["declaredChoiceCount"]
        group["enumeratedCardinalitySum"] += fields["enumeratedCardinality"]
        group["usingSharedList"] += bool(spec["shared"])
        dimension_details.append({"name": spec["name"], "category": spec["category"],
                                  "choices": len(choices), "shared_list": spec["shared"],
                                  "multiple": spec["multiple"], "customEntries": spec["customEntries"]})
    check("Dimension domains, occurrence order, cardinalities and flags match originals",
          not dimension_failures, {"dimensions_checked": len(axis_specs), "failures": dimension_failures})

    counts = {
        "nodes": len(nodes), "edges": len(edges), "dimensions": len(dimensions),
        "additionalEdges": len(edges) - len(hierarchy), "hierarchyEdges": len(hierarchy),
        "nodesByKind": dict(sorted(Counter(node["kind"] for node in nodes).items())),
        "nodesByJsonType": dict(sorted(Counter(node["type"] for node in nodes).items())),
        "nodesBySource": dict(sorted(Counter(node["source"] or "(synthetic)" for node in nodes).items())),
        "edgesByType": dict(sorted(Counter(edge["type"] for edge in edges).items())),
        "dimensionsByCategory": dict(sorted(dimensions_by_category.items())),
        "enumeratedCardinalitySum": sum(row["enumeratedCardinality"] for row in dimensions),
        "maximumEnumeratedAxisCardinality": max(row["enumeratedCardinality"] for row in dimensions),
        "maximumHierarchyDepth": max(node["depth"] for node in nodes)}
    if derived_edges or "derivedEdges" in m["counts"] or "explicitSemanticEdges" in m["counts"]:
        counts["derivedEdges"] = len(derived_edges)
        counts["explicitSemanticEdges"] = len(edges) - len(hierarchy) - len(derived_edges)
    if "coOccurrenceEdges" in m["counts"] or "co-occurrence" in counts["edgesByType"]:
        counts["coOccurrenceEdges"] = counts["edgesByType"].get("co-occurrence", 0)
    check("Every manifest count independently reproduced", counts == m["counts"],
          {"differing_fields": [key for key in sorted(counts.keys() | m["counts"].keys())
                                if counts.get(key) != m["counts"].get(key)]})
    additional_by_type = {key: count for key, count in counts["edgesByType"].items() if key != "contains"}
    check("Additional edge type counts sum to total", sum(additional_by_type.values()) == counts["additionalEdges"])

    return {
        "schema": "catgirl.independent-structural-audit/1", "ok": not errors,
        "scope": "Independent data-only validation of the supplied export against separately retrieved original catalogs. No producer code or application executed.",
        "export_manifest_sha256": digest((export_dir / "manifest.json").read_bytes()),
        "files": file_hashes, "file_hash_note": "Eight members; seven have expected digests. Manifest self-digest is independently calculated, not compared to an embedded expectation.",
        "source_provenance": source_provenance, "counts": counts,
        "additional_edges_by_type": additional_by_type,
        "dimensions": dimension_details, "reconstruction": reconstruction,
        "checks": checks, "errors": errors,
        "limitations": [
            "The original graph.json file, normalize.py source, repository and binary are absent. Their advertised digests, commit and byte-for-byte regeneration remain producer assertions.",
            "Lossless reconstruction means JSON values, types, structure and observed key/array order; source formatting/whitespace is not reconstructed from graph nodes. Exact original source bytes are preserved in the archive and independently compared.",
            "This script validates stored edge integrity and counts, not completeness or runtime meaning of every declaration rule. Semantic edge emission is reviewed separately.",
            "Cardinalities count declared choice IDs in each registered axis. Multi-selection, custom input, conditional activation and runtime state are not expanded.",
            "Manifest digests detect changes relative to this supplied manifest; they do not authenticate its author or attest software provenance."]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("export_directory", type=Path)
    parser.add_argument("original_source_directory", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    try:
        result = audit(args.export_directory, args.original_source_directory)
    except (OSError, ValueError, KeyError, TypeError, IndexError) as exc:
        result = {"ok": False, "errors": [{"type": "input_or_structure_failure", "message": str(exc)}]}
    text = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(text, encoding="utf-8")
    else:
        sys.stdout.write(text)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
