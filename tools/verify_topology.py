"""Check projection proofs against the earlier graph and report connectivity."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def key(edge):
    return edge["from"], edge["to"], edge["type"], edge["qualifier"]


def histogram(values):
    return dict(sorted(Counter(values).items()))


def degrees(vertices, edges):
    outgoing = Counter(edge["from"] for edge in edges)
    incoming = Counter(edge["to"] for edge in edges)
    neighbors = defaultdict(set)
    for edge in edges:
        neighbors[edge["from"]].add(edge["to"])
        neighbors[edge["to"]].add(edge["from"])
    return {"edgeRecords": len(edges), "orderedEndpointPairs": len({key(edge)[:2] for edge in edges}),
            "inDegreeHistogram": histogram(incoming[v] for v in vertices),
            "outDegreeHistogram": histogram(outgoing[v] for v in vertices),
            "totalDegreeHistogram": histogram(incoming[v] + outgoing[v] for v in vertices),
            "distinctNeighborHistogram": histogram(len(neighbors[v]) for v in vertices)}


def topology(previous, current):
    for name in ("contract", "root", "vertices", "dimensions", "sources", "layout"):
        require(previous.get(name) == current.get(name), f"Changed existing {name}")
    original = previous["edges"]
    require(current["edges"][:len(original)] == original, "Existing edge changed or moved")
    vertices = {node["id"]: node for node in current["vertices"]}
    hierarchy = [edge for edge in original if edge["type"] == "contains"]
    explicit = [edge for edge in original if edge["type"] != "contains"]
    derived = current["edges"][len(original):]
    require(bool(derived), "No derived edges")
    require(len(set(map(key, current["edges"]))) == len(current["edges"]), "Duplicate edge")
    require(all(edge["from"] in vertices and edge["to"] in vertices and edge["weight"] == 1.0
                for edge in current["edges"]), "Missing endpoint or unsupported weight")
    parent = {edge["to"]: edge["from"] for edge in hierarchy}
    axes = {row["vertex"]: row for row in current["dimensions"]}
    names = {row["name"]: vertex for vertex, row in axes.items()}
    membership = defaultdict(set)
    for axis, row in axes.items():
        for choice in row["choices"]:
            membership[choice["vertex"]].add(axis)
    entities = set(axes) | membership.keys()

    def nearest(vertex, candidates):
        while vertex is not None and vertex not in candidates:
            vertex = parent.get(vertex)
        return vertex

    # Reconstruct the exact permitted contributions from the original hierarchy and field relations.
    allowed = {"uses-list", "includes-slot", "main-slot", "covers-slot", "exposes-slot", "selects-modesty",
               "requires-theme", "uses-property", "removes-property", "template-input", "template-condition",
               "piece-template-property", "prefab-default", "default", "fixed", "allows-value"}
    resolved = Counter((key(edge)[0], *key(edge)[2:]) for edge in explicit)
    old_keys = set(map(key, original))
    expected = {}
    declared_scopes = {}
    for witness, target, kind, qualifier in map(key, explicit):
        owner = nearest(parent.get(witness), entities)
        if (kind not in allowed or owner is None or witness in entities or owner == target or
                resolved[witness, kind, qualifier] != 1):
            continue
        # Canonical ID path segments retain literal key identity for these schema fields.
        parts = vertices[witness]["pointer"][len(vertices[owner]["pointer"]):].split("/")[1:]
        parts = [part.replace("~1", "/").replace("~0", "~") for part in parts]
        scope = None
        field = qualifier
        if kind == "prefab-default":
            require(len(parts) == 2 and parts[0] == "defaults", "Unexpected prefab provenance")
            field = parts[1]
            scope = names["outfits.slot.full" if field == "outfit" else "catalog." + field]
        elif kind == "requires-theme":
            scope = names["catalog.theme"]
        elif kind in {"default", "fixed", "allows-value"}:
            if vertices[owner]["source"] == "outfits" and vertices[owner]["pointer"].startswith("/slots/") and parts[0] == "props":
                field = parts[1]
                scope = names["outfits.property." + field]
            elif kind != "default" or target not in axes or not qualifier.startswith("@"):
                continue
        if scope is not None:
            require(scope in membership.get(target, ()) or (target in axes and qualifier.startswith("@")),
                    f"Target is outside its declared scope: {witness}")
            declared_scopes[witness, target, kind, qualifier] = scope
        lifted = owner, target, kind, field
        if lifted not in old_keys:
            proof = expected.setdefault(lifted, {"rule": "source-owner", "declarations": set()})
            proof["declarations"].add(witness)
            if scope is not None:
                proof["scope"] = scope
    for proof in expected.values():
        proof["declarations"] = sorted(proof["declarations"])
    require({key(edge): edge["provenance"] for edge in derived} == expected, "Derived edge or evidence delta differs")
    require(all(set(edge) == {"from", "to", "type", "qualifier", "weight", "provenance"} for edge in derived),
            "Unexpected metadata on derived relation")

    def dimension(vertex, scope=None):
        if vertex in axes:
            return vertex
        option = nearest(vertex, membership)
        if option is not None:
            choices = membership[option]
            if scope in choices:
                return scope
            if len(choices) == 1:
                return next(iter(choices))
            return None
        return nearest(vertex, axes)

    def connectivity(edges):
        pairs = Counter()
        canonical_cross, unassigned = 0, 0
        regions = Counter()
        for edge in edges:
            start, end, *_ = key(edge)
            regions[vertices[start]["source"] or "(root)", vertices[end]["source"] or "(root)"] += 1
            origin = dimension(start)
            target = dimension(end, edge.get("provenance", {}).get("scope") or declared_scopes.get(key(edge)))
            if origin is None or target is None:
                unassigned += 1
            elif origin != target:
                pairs[axes[origin]["name"], axes[target]["name"]] += 1
                canonical_cross += start in entities and end in entities
        components = []
        neighbors = defaultdict(set)
        for a, b in pairs:
            neighbors[a].add(b)
            neighbors[b].add(a)
        unseen = set(names)
        while unseen:
            pending = [unseen.pop()]
            size = 0
            while pending:
                axis = pending.pop()
                size += 1
                additions = neighbors[axis] & unseen
                unseen.difference_update(additions)
                pending.extend(additions)
            components.append(size)
        return {"crossDimensionEdges": sum(pairs.values()), "crossDimensionCanonicalEdges": canonical_cross,
                "orderedDimensionPairs": len(pairs), "weakComponentSizes": sorted(components, reverse=True),
                "edgesWithoutTwoAssignedDimensions": unassigned,
                "dimensionPairs": [{"from": a, "to": b, "edges": count} for (a, b), count in sorted(pairs.items())],
                "sourceRegionPairs": [{"from": a, "to": b, "edges": count} for (a, b), count in sorted(regions.items())]}

    # Full pair breakdowns are most useful for semantic layers; the hierarchy stays unchanged.
    result = {}
    for name, edges in (("hierarchy", hierarchy), ("explicit", explicit), ("derived", derived), ("semantic", explicit + derived)):
        result[name] = {**degrees(vertices, edges), "types": dict(sorted(Counter(edge["type"] for edge in edges).items()))}
        if name != "hierarchy":
            result[name]["dimensionConnectivity"] = connectivity(edges)
    return {"preservedVertices": len(vertices), "preservedDimensions": len(axes), "preservedEdges": len(original),
            "totalEdges": len(current["edges"]), "layers": result}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("previous", type=Path)
    parser.add_argument("current", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    before, after = args.previous.read_bytes(), args.current.read_bytes()
    result = topology(json.loads(before), json.loads(after))
    report = {"status": "passed", "beforeSha256": sha256(before).hexdigest(), "datasetSha256": sha256(after).hexdigest(),
              **result}
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    for layer, data in report["layers"].items():
        print(layer, data["edgeRecords"], data.get("dimensionConnectivity", {}).get("crossDimensionEdges", ""))


if __name__ == "__main__":
    main()
