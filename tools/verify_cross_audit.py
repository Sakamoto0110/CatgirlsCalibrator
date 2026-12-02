"""Check a semantic-stage export against the preserved independent reference."""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path


def read(path):
    return json.loads(path.read_bytes())


def key(edge):
    return tuple(edge[field] for field in ("from", "to", "type", "qualifier"))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(reference, export, map_path):
    previous = reference / "export"
    for name in ("catalog.json", "outfits.json", "prefabs.json"):
        content = (export / "source" / name).read_bytes()
        require(content == (previous / "source" / name).read_bytes() == (reference / "original" / name).read_bytes(),
                f"Source bytes changed: {name}")

    nodes = read(export / "nodes.json")
    edges = read(export / "edges.json")
    dimensions = read(export / "dimensions.json")
    old_edges = read(previous / "edges.json")
    old_dimensions = read(previous / "dimensions.json")
    require(nodes == read(previous / "nodes.json"), "A node or its source identity changed")
    authored = lambda row: {k: v for k, v in row.items() if k != "auditDerived"}
    require(list(map(authored, dimensions)) == list(map(authored, old_dimensions)),
            "A registered dimension, declaration, or choice changed")
    old = {key(row): row for row in old_edges}
    new = {key(row): row for row in edges}
    expected = {key(item["edge"]): item["edge"] for item in
                read(reference / "cruzamento.json")["cat_guard_coverage"]["candidate_change"]["additions"]}
    added = {item: edge for item, edge in new.items() if item not in old}
    require(len(new) == len(edges) and all(new.get(item) == edge for item, edge in old.items()),
            "A prior relation changed or a key was repeated")
    require(added == expected and len(added) == 25, "The actual relation delta differs from the independent candidate list")
    kinds = Counter(edge["type"] for edge in edges)
    require((len(nodes), len(dimensions), kinds["contains"], kinds["template-condition"], len(edges)) ==
            (4429, 70, 4428, 35, 5722), "Unexpected graph counts")
    require(all(edge["weight"] == 1.0 for edge in edges), "A uniform edge weight changed")

    by_id = {row["id"]: row for row in nodes}
    new_indices = {key(row): index for index, row in enumerate(edges)}
    affected = {}
    for previous_axis, axis in zip(old_dimensions, dimensions, strict=True):
        before = previous_axis["auditDerived"]
        derived = axis["auditDerived"]
        require(before["optionDomain"] == derived["optionDomain"], f"Option domain changed for {axis['name']}")
        other = ("relatedEdgeIndices", "conditionEvidence")
        require({k: v for k, v in before.items() if k not in other} ==
                {k: v for k, v in derived.items() if k not in other}, f"Unexpected metadata changes for {axis['name']}")
        origin = by_id[axis["vertex"]]
        subtree = origin["pointer"] + "/"
        extra = {new_indices[item] for item, edge in added.items() if edge["to"] == axis["vertex"] or
                 (by_id[edge["from"]]["source"] == origin["source"] and by_id[edge["from"]]["pointer"].startswith(subtree))}
        complete = lambda indices: sorted({new_indices[key(old_edges[index])] for index in indices} | extra)
        require(derived["relatedEdgeIndices"] == complete(before["relatedEdgeIndices"]),
                f"Unexpected related edge indices for {axis['name']}")
        require(derived["conditionEvidence"]["conditionRelatedEdgeIndices"] ==
                complete(before["conditionEvidence"]["conditionRelatedEdgeIndices"]),
                f"Unexpected condition edge indices for {axis['name']}")
        require(derived["conditionEvidence"]["authoredFieldLocations"] == before["conditionEvidence"]["authoredFieldLocations"],
                f"Unexpected authored condition locations for {axis['name']}")
        if extra:
            affected[axis["name"]] = len(extra)

    overlay = read(map_path)
    base = read(reference / "mapa_macros_grafo.json")
    require({k: v for k, v in overlay.items() if k not in ("status", "generated_revision")} ==
            {k: v for k, v in base.items() if k != "status"}, "The audited classification changed")
    manifest = read(export / "manifest.json")
    digest = sha256(map_path.read_bytes()).hexdigest()
    require(overlay["generated_revision"]["dataset_sha256"] == manifest["snapshot"]["sha256"] and
            manifest["semanticProjection"]["sha256"] == digest, "Map and manifest do not bind the same dataset")
    registered = {axis["vertex"]: axis["auditDerived"]["optionDomain"]["vertex"] for axis in dimensions}
    mapped = {}
    for anchor in overlay["anchors"]:
        node = by_id[anchor["vertex"]]
        require(node["pointer"] == anchor["pointer"] and node["source"] + ".json" == anchor["source"],
                "A map anchor has different provenance")
        domain = anchor["option_domain_vertex"]
        require(domain in by_id and anchor["vertex"] not in mapped, "Invalid or repeated mapped identity")
        mapped[anchor["vertex"]] = domain
    shared = {"catalog#/k:lists/k:colors", "catalog#/k:lists/k:patterns"}
    require(len(mapped) == 72 and mapped == registered | {node: node for node in shared},
            "The map does not cover exactly the registered axes and canonical domains")
    assignments = Counter(vertex for macro in overlay["macros"] for ids in macro["subdomains"].values() for vertex in ids)
    require(len(overlay["macros"]) == 8 and assignments == Counter(mapped.keys()), "Macro memberships differ from anchor identities")
    return {
        "status": "passed",
        "historicalCommit": base["base_export"]["producer_commit_reported"],
        "generatedDatasetSha256": manifest["snapshot"]["sha256"],
        "mapSha256": digest,
        "sourceFilesPreserved": 3,
        "nodesPreserved": len(nodes),
        "dimensionsPreserved": len(dimensions),
        "priorEdgesPreserved": len(old),
        "exactAdditions": sorted(added.values(), key=key),
        "counts": {"hierarchical": kinds["contains"], "templateCondition": kinds["template-condition"],
                   "additional": len(edges) - kinds["contains"], "total": len(edges)},
        "affectedDimensionConditionIndices": affected,
        "anchorsVerified": len(mapped),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("export", type=Path)
    parser.add_argument("map", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    result = check(args.reference, args.export, args.map)
    args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
