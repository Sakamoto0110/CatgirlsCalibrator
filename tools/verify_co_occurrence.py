"""Reconstruct prefab observations independently and compare semantic connectivity."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path

from verify_topology import histogram, key, require


def path_segment(value):
    return value.replace("~", "~0").replace("/", "~1")


def expected_edges(graph, nodes, sources):
    by_pointer = {(node["source"], node["pointer"]): vertex for vertex, node in nodes.items()}
    axes = {axis["name"]: axis for axis in graph["dimensions"]}
    options = {}
    for name, axis in axes.items():
        by_value = defaultdict(list)
        for choice in axis["choices"]:
            by_value[choice["sourceId"]].append(choice["vertex"])
        options[name] = by_value
    outfits = sources["outfits"]["slots"]["full"]["pieces"]
    restrictions = {by_pointer["outfits", f"/slots/full/pieces/{i}"]: piece["theme"]
                    for i, piece in enumerate(outfits) if "theme" in piece}
    evidence = defaultdict(lambda: defaultdict(set))
    declarations = defaultdict(set)
    for i, preset in enumerate(sources["prefabs"]["prefabs"]):
        prefix = f"/prefabs/{i}"
        prefab = by_pointer["prefabs", prefix]
        defaults = preset["defaults"]
        observed = {}
        for field, value in defaults.items():
            axis_name = "outfits.slot.full" if field == "outfit" else "catalog." + field
            if not isinstance(value, str) or value.startswith("@"):
                continue
            candidates = options.get(axis_name, {}).get(value, ())
            if len(candidates) == 1:
                observed[field] = (candidates[0], axes[axis_name]["vertex"])
        for left, (a, first_axis) in observed.items():
            for right, (b, second_axis) in observed.items():
                if a >= b or first_axis == second_axis:
                    continue
                required = restrictions.get(a, restrictions.get(b))
                theme = ""
                if required is not None:
                    if defaults.get("theme") != required or "theme" not in observed:
                        continue
                    theme = observed["theme"][0]
                pair = a, b
                evidence[pair][first_axis, second_axis, theme].add(prefab)
                declarations[pair].update(by_pointer["prefabs", prefix + "/defaults/" + path_segment(field)]
                                          for field in (left, right))
    result = {}
    for (a, b), scopes in evidence.items():
        contexts = []
        for (axis_a, axis_b, theme), prefabs in sorted(scopes.items()):
            row = {"fromAxis": axis_a, "toAxis": axis_b, "prefabs": sorted(prefabs)}
            if theme:
                row["requiredTheme"] = theme
            contexts.append(row)
        result[a, b] = {"from": a, "to": b, "type": "co-occurrence", "qualifier": "prefab-defaults",
                        "weight": 1.0, "direction": "undirected", "provenance": {
                            "rule": "prefab-default-co-occurrence", "declarations": sorted(declarations[a, b]),
                            "coOccurrence": {"applicability": "prefab-selected-unlocked",
                                             "frequency": len(set().union(*scopes.values())), "contexts": contexts}}}
    return result


def weak_metrics(vertices, pairs):
    adjacency = {v: set() for v in vertices}
    for a, b in pairs:
        adjacency[a].add(b)
        adjacency[b].add(a)
    unseen = set(vertices)
    sizes = []
    while unseen:
        pending = [unseen.pop()]
        size = 0
        while pending:
            vertex = pending.pop()
            size += 1
            more = unseen & adjacency[vertex]
            unseen.difference_update(more)
            pending.extend(more)
        sizes.append(size)
    connected = {v for v in vertices if adjacency[v]}
    return {"weakComponents": len(sizes), "componentSizeHistogram": histogram(sizes),
            "largestWeakComponent": max(sizes, default=0), "uniqueNeighborDegreeHistogram": histogram(
                len(neighbors) for neighbors in adjacency.values()), "isolated": len(vertices) - len(connected)}, connected


def compare(previous, current, sources):
    for field in ("contract", "root", "vertices", "dimensions", "sources", "layout"):
        require(previous.get(field) == current.get(field), f"Changed existing {field}")
    original = previous["edges"]
    require(current["edges"][:len(original)] == original, "Existing edge data or ordering changed")
    require(len(set(map(key, current["edges"]))) == len(current["edges"]), "Duplicate edge record")
    nodes = {node["id"]: node for node in current["vertices"]}
    observed = current["edges"][len(original):]
    exact = expected_edges(current, nodes, sources)
    require(bool(exact), "The catalog contributes no observations")
    require({(e["from"], e["to"]): e for e in observed} == exact, "Co-occurrence records or evidence differ")

    hierarchy = [edge for edge in original if edge["type"] == "contains"]
    semantic = [edge for edge in original if edge["type"] != "contains"]
    def pair(edge):
        return tuple(sorted((edge["from"], edge["to"])))

    old_pairs = set(map(pair, semantic))
    added_pairs = set(exact)
    new_pairs = old_pairs | added_pairs
    before, before_reached = weak_metrics(nodes, old_pairs)
    after, after_reached = weak_metrics(nodes, new_pairs)
    for summary, edges in ((before, semantic), (after, semantic + observed)):
        incidence = Counter(v for e in edges for v in (e["from"], e["to"]))
        summary.update(edgeRecords=len(edges), uniquePairs=len(set(map(pair, edges))),
                       edgeDegreeHistogram=histogram(incidence[v] for v in nodes))

    names = {axis["vertex"]: axis["name"] for axis in current["dimensions"]}
    membership = defaultdict(set)
    for axis in current["dimensions"]:
        for option in axis["choices"]:
            membership[option["vertex"]].add(axis["vertex"])
    parent = {edge["to"]: edge["from"] for edge in hierarchy}

    def axis_for(vertex, scope=None):
        while vertex is not None:
            if vertex in names:
                return vertex
            if vertex in membership:
                axes = membership[vertex]
                return scope if scope in axes else next(iter(axes)) if len(axes) == 1 else None
            vertex = parent.get(vertex)
        return None

    old_axis_pairs = set()
    for edge in semantic:
        a = axis_for(edge["from"])
        b = axis_for(edge["to"], edge.get("provenance", {}).get("scope"))
        if a is not None and b is not None and a != b:
            old_axis_pairs.add(tuple(sorted((a, b))))
    scope_edges = [scope for e in observed for scope in e["provenance"]["coOccurrence"]["contexts"]]
    added_axis_pairs = {tuple(sorted((scope["fromAxis"], scope["toAxis"]))) for scope in scope_edges}
    recent_axes = added_axis_pairs - old_axis_pairs
    before_axes, _ = weak_metrics(names, old_axis_pairs)
    after_axes, _ = weak_metrics(names, old_axis_pairs | added_axis_pairs)

    reports = [e["provenance"]["coOccurrence"] for e in observed]
    return {"vertices": len(nodes), "dimensions": len(names), "hierarchicalEdges": len(hierarchy),
            "preservedEdges": len(original), "totalEdges": len(current["edges"]), "coOccurrenceEdges": len(observed),
            "firstConnectionsBetweenVertexPairs": len(added_pairs - old_pairs),
            "firstConnectionsIncludingHierarchy": len(added_pairs - old_pairs - set(map(pair, hierarchy))),
            "previouslyIsolatedVerticesConnected": sorted(after_reached - before_reached),
            "supportFrequencyHistogram": histogram(e["frequency"] for e in reports),
            "distinctSupportingPrefabs": len({prefab for scope in scope_edges for prefab in scope["prefabs"]}),
            "semanticVertices": {"before": before, "after": after},
            "dimensionPairs": {"before": len(old_axis_pairs), "after": len(old_axis_pairs | added_axis_pairs),
                               "newPairs": sorted(sorted((names[a], names[b])) for a, b in recent_axes),
                               "beforeConnectivity": before_axes, "afterConnectivity": after_axes}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("previous", type=Path)
    parser.add_argument("current", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, default=Path("data/source"))
    args = parser.parse_args()
    before, after = args.previous.read_bytes(), args.current.read_bytes()
    graph = json.loads(after)
    sources = {}
    for name, meta in graph["sources"].items():
        raw = (args.source / (name + ".json")).read_bytes()
        require(meta == {"bytes": len(raw), "sha256": sha256(raw).hexdigest()}, f"Source digest changed for {name}")
        sources[name] = json.loads(raw)
    result = {"status": "passed", "beforeSha256": sha256(before).hexdigest(), "datasetSha256": sha256(after).hexdigest(),
              **compare(json.loads(before), graph, sources)}
    args.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(json.dumps({k: result[k] for k in ("coOccurrenceEdges", "firstConnectionsBetweenVertexPairs",
                                           "previouslyIsolatedVerticesConnected")}))


if __name__ == "__main__":
    main()
