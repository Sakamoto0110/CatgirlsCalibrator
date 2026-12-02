"""Generate isolated catalog revisions and linear-size scalability fixtures."""

from hashlib import sha256
from pathlib import Path
import argparse
import json
import subprocess
import sys
import uuid


ROOT = Path(__file__).resolve().parents[1]
BASE = "synthetic#/k:definitions/k:material"
SHARED = "synthetic#/k:definitions/k:shared"
OPTION = BASE + "/k:options/id:"
SOURCE = "synthetic#"
DEPTH = 520
TERMINAL = SOURCE + "/k:deep" + "/k:branch" * DEPTH + "/k:value"
COLORS = "catalog#/k:lists/k:colors"


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def generate(directory, size, revision):
    directory.mkdir()
    options = [{"id": f"option-{i:05}", "label": f"Synthetic option {i}", "value": i}
               for i in range(size)]
    if revision in ("v2", "v3"):
        options[0]["label"] = "Edited synthetic option 0"
        if revision == "v2":
            options.pop(1)
        options.reverse()
        options.append({"id": "appended", "label": "Appended option", "value": -1})

    level = {"value": "Synthetic terminal node"}
    for _ in range(DEPTH):
        level = {"branch": level}
    doc = {"definitions": {"material": {"label": "Synthetic materials", "dimension": True, "options": options},
                           "shared": {"label": "Synthetic shared choice"}},
           "deep": level, "categories": {"experimental": {"label": "Synthetic categories"}}}
    if revision in ("v2", "v3"):
        doc["definitions"]["finish"] = {"label": "Synthetic finish", "dimension": True, "options": [{"id": "matte", "label": "Matte"}]}
        doc["families"] = {"fit": {"label": "Unassigned dimension", "dimension": True, "options": [{"id": "fit"}]}}
    write(directory / "synthetic.json", doc)

    declarations = {"dimensions": [{"vertex": SHARED, "optionDomain": COLORS, "name": "synthetic.shared"}], "relations": []}
    for i, option in enumerate(options):
        current = OPTION + option["id"]
        declarations["relations"].append({"from": BASE, "to": current, "type": "scenario-reference"})
        if i:
            declarations["relations"].append({"from": OPTION + options[i - 1]["id"], "to": current, "type": "scenario-neighbor"})
    write(directory / "declarations.json", declarations)

    legacy = json.loads((ROOT / "data/mapa_macros_grafo.json").read_bytes())
    macros = legacy["macros"]
    extra = [
        {"id": "synthetic", "label": "Synthetic materials",
         "subdomains": {"definitions": {"label": "Test definitions", "vertices": [BASE, SHARED]}}},
        {"id": "categories", "label": "Synthetic categories",
         "subdomains": {"general": ["synthetic#/k:categories"]}},
    ]
    if revision in ("v2", "v3"):
        extra.insert(0, {"id": "finish", "label": "Synthetic finish",
                         "subdomains": {"finish": ["synthetic#/k:definitions/k:finish"]}})
        # Reorder the configured regions independently of the authored IDs.
        macros.reverse()
    write(directory / "classification.json", {
        "schema": "catgirl.classification/1", "macros": extra + macros if revision != "v1" else macros + extra,
        "content": {SOURCE: ["synthetic", "restricted-test"], BASE: ["synthetic", "material-test"]},
    })
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/normalize.py"), "--source", str(ROOT / "data/source"),
                    "--extra", str(directory / "synthetic.json"), "--declarations", str(directory / "declarations.json"),
                    "--output", str(directory / "graph.json"), "--evidence", str(directory / "normalization.json")],
                   cwd=ROOT, check=True, stdout=subprocess.DEVNULL)


def overlay(directory, digest):
    entries = [
        ("compatible", BASE, "catalog#/k:vars/k:species", "undirected", 0.85),
        ("incompatible", BASE, "catalog#/k:vars/k:species", "directed", 0.30),
        ("requires", SOURCE, TERMINAL, "directed", 1.0),
        ("prefers", BASE, OPTION + "option-00001", "directed", 0.0),
        ("similar", OPTION + "option-00003", OPTION + "option-00005", "undirected", 0.60),
        ("association", BASE, SHARED, "undirected", None),
    ]
    links = []
    for index, (kind, start, end, direction, intensity) in enumerate(entries):
        row = {"id": str(uuid.uuid5(uuid.NAMESPACE_URL, f"explorer-synthetic-relation-{index}")),
               "from": start, "to": end, "type": kind, "direction": direction,
               "description": f"TEST ONLY / {kind}", "origin": "manual", "datasetSha256": digest,
               "createdAt": "2026-12-02T12:00:00.000Z", "updatedAt": "2026-12-02T12:00:00.000Z"}
        if intensity is not None:
            row["intensity"] = intensity
        links.append(row)
    write(directory / "fixture-links.json", {"schema": "catgirl.manual-links/2", "datasetSha256": digest, "links": links})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True)
    cases = [("v1", 120, "v1"), ("v2", 120, "v2"), ("v3", 120, "v3"),
             ("scale-small", 600, "v1"), ("scale-medium", 4000, "v1"), ("scale-large", 12000, "v1")]
    for name, size, revision in cases:
        folder = output / name
        generate(folder, size, revision)
        if name == "v1":
            overlay(output, sha256((folder / "graph.json").read_bytes()).hexdigest())
        info = json.loads((folder / "normalization.json").read_bytes())
        print(f"{name}: {info['vertices']} vertices, {info['edges']} edges, depth {info['maximumDepth']}", flush=True)


if __name__ == "__main__":
    main()
