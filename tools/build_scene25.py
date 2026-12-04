"""Build the isolated scene graph from the cumulative catalog and its scene extension."""

import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path


def read(path):
    return json.loads(path.read_bytes())


def write(path, obj):
    path.write_bytes((json.dumps(obj, ensure_ascii=False, separators=(",", ":")) + "\n").encode())


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def main(root, output):
    output.mkdir(parents=True, exist_ok=True)
    rules = root / "data/scene25.json"
    book = read(rules)
    data = root / "data"
    base = read(data / "graph.json")
    variables = read(data / "source/catalog.json")["vars"]
    names = set(variables)
    if set(book["fieldScopes"]) != names | {"sceneAccentColor"}:
        raise ValueError("Every catalog variable needs an explicit 2.5 scope")
    axes = [{"vertex": "scene25#/k:fieldScopes/k:sceneAccentColor",
             "optionDomain": "catalog#/k:lists/k:colors", "name": "scene.sceneAccentColor"}]
    lists = {"actions": "action", "action2": "action2",
             "interactionTypes": "interaction", "responseTypes": "response"}
    for key, axis in lists.items():
        path = f"scene25#/k:{key}"
        axes.append({"vertex": path, "optionDomain": path, "name": "scene." + axis})
    edges = []
    catalog_axes = {d["name"].removeprefix("catalog."): d for d in base["dimensions"]
                    if d["name"].startswith("catalog.")}
    for group, allowed, target_group, kind in [
        ("actions", "allowedAction2Ids", "action2", "allows-action-complement"),
        ("interactionTypes", "allowedResponseIds", "responseTypes", "allows-interaction-response"),
    ]:
        targets = {row["id"] for row in book[target_group]}
        for row in book[group]:
            for value in row[allowed]:
                if value not in targets:
                    raise ValueError(f"Unresolved {kind}: {value}")
                edges.append({"from": f"scene25#/k:{group}/id:{row['id']}",
                              "to": f"scene25#/k:{target_group}/id:{value}", "type": kind, "qualifier": allowed})
    for group in lists:
        for row in book[group]:
            for requirement in ("requires", "requiresSource", "requiresTarget"):
                for field, values in row.get(requirement, {}).items():
                    if book["fieldScopes"].get(field) != "character":
                        raise ValueError(f"Invalid rule scope: {field}")
                    options = {opt["sourceId"]: opt["vertex"] for opt in catalog_axes[field]["choices"]}
                    for value in values:
                        edges.append({"from": f"scene25#/k:{group}/id:{row['id']}", "to": options[value],
                                      "type": "requires-scoped-value", "qualifier": requirement + ":" + field})
            for pose in row.get("requiresPose", []):
                field, value = pose.split(":", 1)
                axis = next(d for d in base["dimensions"] if d["name"] == "prefabs.selection") if field == "prefabId" else catalog_axes[field]
                target = next(opt["vertex"] for opt in axis["choices"] if opt["sourceId"] == value)
                edges.append({"from": f"scene25#/k:{group}/id:{row['id']}", "to": target,
                              "type": "requires-scoped-value", "qualifier": "requiresPose:" + field})
    for field, options in book["sceneContext"].items():
        if book["fieldScopes"].get(field) != "scene":
            raise ValueError(f"Invalid contextual field: {field}")
        choices = {row["id"] for row in variables[field]["options"]}
        if not set(options) <= choices:
            raise ValueError(f"Unresolved contextual options: {field}")
        for option, variant in options.items():
            witness = f"scene25#/k:sceneContext/k:{field}/k:{option}"
            if isinstance(variant, dict):
                witness += "/k:text"
                variant = variant["text"]
            for token in sorted(set(re.findall(r"\{\{(\w+)\}\}", variant))):
                if book["fieldScopes"].get(token) != "scene":
                    raise ValueError(f"Scene option {field}/{option} references non-scene field {token}")
                target = axes[0]["vertex"] if token == "sceneAccentColor" else catalog_axes[token]["vertex"]
                edges.append({"from": witness, "to": target, "type": "template-input", "qualifier": token})
    for field, values in book["backgroundFields"].items():
        if book["fieldScopes"].get(field) != "scene" or not set(values) <= {
            row["sourceId"] for row in catalog_axes["background"]["choices"]
        }:
            raise ValueError(f"Unresolved background applicability: {field}")

    declarations = output / "declarations.json"
    graph_path = output / "graph.json"
    evidence = output / "normalization.json"
    write(declarations, {"dimensions": axes, "relations": edges})
    subprocess.run([sys.executable, "-B", str(root / "tools/normalize.py"),
                    "--source", str(data / "source"), "--extra", str(rules),
                    "--declarations", str(declarations), "--output", str(graph_path),
                    "--evidence", str(evidence)], check=True)
    graph = read(graph_path)
    diagnostics = read(evidence)
    if diagnostics["unresolvedReferences"] or diagnostics["ambiguousReferences"]:
        raise ValueError("The combined graph contains unresolved declarations")
    graph["layout"].setdefault("annotationSubtrees", []).append("scene25#")
    scopes = [f"scene25#/k:fieldScopes/k:{field}" for field, var in variables.items() if var.get("sceneOnly")]
    graph["layout"].setdefault("annotationLeaves", []).extend(sorted(scopes))
    write(graph_path, graph)
    graph_hash = digest(graph_path.read_bytes())
    diagnostics["datasetSha256"] = graph_hash
    write(evidence, diagnostics)
    mapping = read(data / "mapa_macros_grafo.json")
    mapping["generated_revision"].update(dataset_sha256=graph_hash, edges=len(graph["edges"]))
    write(output / "mapa_macros_grafo.json", mapping)
    fingerprints = {k + ".json": v["sha256"] for k, v in graph["sources"].items()}
    catalog_ref = "sha256:" + digest("".join(f"{n}={v}\n" for n, v in sorted(fingerprints.items())).encode())
    (output / "scene25.json").write_bytes(rules.read_bytes())
    write(output / "manifest.json", {"schemaVersion": "catgirl.scene-catalog/1", "catalogRef": catalog_ref,
          "files": fingerprints, "graphSha256": graph_hash, "statistics": graph["statistics"]})


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
