"""Build a deterministic, isolated scale catalog through the production normalizer."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SCOPES = 12
OPTIONS = 48


def fixture(folder, size):
    base = json.loads((ROOT / "data/graph.json").read_bytes())["statistics"]["vertices"]
    axes = max(1, round((size - base) / (OPTIONS * 3.25 + 5)))
    families = {f"region-{i:02}": {} for i in range(SCOPES)}
    document = {"regions": families}
    relations = []
    axis_ids = []
    for i in range(axes):
        family = f"region-{i % SCOPES:02}"
        key = f"axis-{i:05}"
        records = []
        families[family][key] = {"dimension": True, "label": f"Scale axis {i}", "options": records}
        axis_id = f"scale_fixture#/k:regions/k:{family}/k:{key}"
        axis_ids.append(axis_id)
        for j in range(OPTIONS):
            row = {"id": f"choice-{j:02}", "label": f"Choice {j}"}
            if j % 8 == 0:
                row["detail"] = {"sample": j}
            records.append(row)

    def choice(axis, index):
        return f"{axis_ids[axis]}/k:options/id:choice-{index:02}"

    for i, axis_id in enumerate(axis_ids):
        def link(start, end, kind):
            relations.append({"from": start, "to": end, "type": kind})

        link(axis_id, "catalog#/k:vars/k:camera", "scale-bridge")
        link(axis_id, axis_ids[(i + 1) % axes], "scale-region-ring")
        for j in range(OPTIONS):
            option = choice(i, j)
            link(option, choice(i, (j + 1) % OPTIONS), "scale-option-cycle")
            if i % 3 != 0:
                link(axis_id, option, "scale-hub")
            if i % 4 != 0 or j % 4 == 0:
                link(option, choice((i + 1) % axes, (j + i) % OPTIONS), "scale-transverse")

    extra = folder / "scale_fixture.json"
    declaration = folder / "declarations.json"
    extra.write_text(json.dumps(document, separators=(",", ":")), encoding="utf-8")
    declaration.write_text(json.dumps({"relations": relations}, separators=(",", ":")), encoding="utf-8")
    shutil.copyfile(ROOT / "data/mapa_macros_grafo.json", folder / "mapa_macros_grafo.json")
    return ["--extra", str(extra), "--declarations", str(declaration)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="New fixture directory under .local")
    parser.add_argument("--target", type=int, help="Approximate vertex total; omit for real catalog")
    args = parser.parse_args()
    folder = args.output.resolve()
    if not folder.is_relative_to(ROOT / ".local"):
        parser.error("Scale outputs belong under .local")
    folder.mkdir(parents=True)
    if args.target is None:
        shutil.copyfile(ROOT / "data/mapa_macros_grafo.json", folder / "mapa_macros_grafo.json")
        extra = []
    else:
        extra = fixture(folder, args.target)
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/normalize.py"), *extra,
                    "--output", str(folder / "graph.json"), "--evidence", str(folder / "normalization.json"),
                    "--timings", str(folder / "normalization-timings.json")], check=True, cwd=ROOT)
    if args.target is None and (folder / "graph.json").read_bytes() != (ROOT / "data/graph.json").read_bytes():
        raise RuntimeError("Real benchmark graph differs from production bytes")


if __name__ == "__main__":
    main()
