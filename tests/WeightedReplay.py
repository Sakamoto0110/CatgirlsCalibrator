"""Verify the Explorer replay against the recorded native pilot and optional CLI."""

import argparse
from collections import Counter
from copy import deepcopy
import hashlib
import json
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


MODES = ("low", "normal", "high", "chaos")


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def write(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


def digest(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def run(*args, check=True):
    return subprocess.run([str(arg) for arg in args], check=check, capture_output=True,
                          encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW)


def unpack(result):
    result = deepcopy(result)
    sampling = result["sampling"]
    sampling.pop("counts")
    sampling["draws"] = [{"seed": seed, "id": name} for seed, name in enumerate(sampling.pop("drawIds"))]
    return result


def candidates(result):
    return {row["id"]: row for row in result["candidates"]}


def check_case(result, expected):
    result, expected = deepcopy(result), deepcopy(expected)
    result.pop("sampling", None)
    expected.pop("sampling", None)
    for row in expected["candidates"]:
        row.pop("probability", None)
    assert result == expected, (result, expected)


def verify_report(report, reference, args):
    engine = report["graphEngine"]
    manifest = read(args.sdk_manifest)
    dll = Path(engine["path"])
    assert dll.resolve() == args.explorer.with_name("CatgirlGraphEngine.dll").resolve()
    assert engine["sha256"] == digest(dll) == manifest["files"][manifest["runtime"]]
    assert engine["abiVersion"] == manifest["abiVersion"] == 1 and engine["weightedSelection"]
    assert engine["version"] == manifest["version"] and engine["sdkId"] == manifest["sdkId"]
    assert report["executableSha256"] == digest(args.explorer)
    assert report["inputs"]["catalogRef"] == reference["catalogRef"]
    assert report["inputs"]["pilotSha256"] == digest(args.pilot)
    catalog = read(args.catalog / "manifest.json")
    assert report["inputs"]["manifestSha256"] == digest(args.catalog / "manifest.json")
    assert report["inputs"]["graphSha256"] == digest(args.catalog / "graph.json") == catalog["graphSha256"]
    assert report["inputs"]["sceneSha256"] == digest(args.catalog / "scene25.json") == catalog["files"]["scene25.json"]
    assert report["seedRange"] == reference["seedRange"] == [0, 32767]
    cases = report["cases"]
    formats = cases["formats"]
    assert {key: formats[key] for key in ("draft", "request")} == reference["fixture"]
    assert formats["rank"]["ranking"] == ["portrait", "landscape"]
    assert formats["rank"]["preferenceRevision"] == formats["request"]["preferenceRevision"]
    assert formats["rank"]["catalogRef"] == reference["catalogRef"]
    assert all(row["breakdown"]["contributionCount"] == 1 for row in formats["rank"]["candidates"])
    for name, selected, expected_section in (
        ("formats", "portrait", "calibration"), ("reading", "reading", "rareReading")
    ):
        for mode in MODES:
            item = cases[name]["range"][mode]
            sampling = item["sampling"]
            expected = reference[expected_section][mode]
            counts = Counter(sampling["drawIds"])
            expected_counts = {key.removesuffix("Draws"): value for key, value in expected.items() if key.endswith("Draws")}
            assert len(sampling["drawIds"]) == 32768 and counts == expected_counts == sampling["counts"]
            assert sampling["mode"] == mode
            share = expected["expected" + selected.title() + "Share"]
            assert math.isclose(candidates(item)[selected]["probability"], share, rel_tol=0, abs_tol=1e-12)
            if "replay" in expected:
                assert cases[name]["probes"][mode]["sampling"]["draws"] == expected["replay"]
            assert item["ranking"] == cases[name]["rank"]["ranking"]
    check_case(cases["camera-conflicts"]["rank"], reference["exhaustiveOracle"])
    for case, control in (("locked-landscape", "locked-landscape"), ("locked-portrait", "locked-portrait"),
                          ("occupied-hands", "occupiedHands"), ("all-blocked", "allBlocked")):
        check_case(cases[case]["rank"], reference["controls"][control])
        allowed = set(cases[case]["rank"]["ranking"])
        for mode in MODES:
            draws = cases[case]["probes"][mode]["sampling"]["draws"]
            assert (len(draws) == 5 if allowed else not draws)
            assert {draw["id"] for draw in draws} == allowed
    zero = cases["neutral"]["rank"]
    assert zero["preferenceRevision"] is None and zero["ranking"] == ["landscape", "portrait"]
    assert all(row["breakdown"]["score"] == 0 and not row["breakdown"]["contributions"]
               for row in zero["candidates"])
    return engine


def verify_rejections(args, reference, folder):
    for variant, message in (
        ("revision", "revision"), ("catalog", "catalog"),
    ):
        changed = {"fixture": deepcopy(reference["fixture"])}
        request = changed["fixture"]["request"]
        if variant == "revision":
            request["preferenceRevision"] += "-stale"
        else:
            request["preferences"]["catalogRef"] = "sha256:" + "0" * 64
        pilot, output = folder / f"{variant}.json", folder / f"{variant}-output.json"
        write(pilot, changed)
        result = run(args.explorer, "--weighted-replay", pilot, output, "--catalog", args.catalog, check=False)
        assert result.returncode != 0 and message in result.stderr.lower() and not output.exists(), result.stderr


def verify_cli(args, report, engine, folder):
    cli_identity = json.loads(run(args.cli, "--identity").stdout)
    assert cli_identity["abiVersion"] == 1 and cli_identity["version"] == engine["version"]
    dll = Path(cli_identity["modulePath"])
    assert dll.resolve() == args.cli.with_name("CatgirlGraphEngine.dll").resolve()
    assert digest(dll) == engine["sha256"]
    cli_identity.update(sha256=digest(dll), executableSha256=digest(args.cli))
    comparisons = []
    draft, request = folder / "draft.json", folder / "request.json"
    for name, item in report["cases"].items():
        write(draft, item.get("draft", report["cases"]["formats"]["draft"]))
        write(request, item["request"])
        assert json.loads(run(args.cli, args.catalog, "weighted-rank", draft, request).stdout) == item["rank"], name
        comparisons.append(name + "/rank")
        for mode in MODES:
            if "probes" not in item:
                continue
            payload = dict(item["request"], temperature=mode, seeds=[0, 1, 20261206, 2**64 - 1, 20261206])
            write(request, payload)
            assert json.loads(run(args.cli, args.catalog, "weighted-sample", draft, request).stdout) == item["probes"][mode]
            comparisons.append(name + "/" + mode + "/probes")
            if "range" in item:
                write(request, dict(payload, seeds=list(range(32768))))
                assert json.loads(run(args.cli, args.catalog, "weighted-sample", draft, request).stdout) == unpack(item["range"][mode])
                comparisons.append(name + "/" + mode + "/range")
    return {"identity": cli_identity, "comparisons": comparisons}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("explorer", type=Path)
    parser.add_argument("pilot", type=Path)
    parser.add_argument("catalog", type=Path)
    parser.add_argument("sdk_manifest", type=Path)
    parser.add_argument("--cli", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    reference = read(args.pilot)
    with TemporaryDirectory(prefix="weighted-replay-", dir=Path.cwd()) as temporary:
        folder = Path(temporary)
        output = args.output or folder / "replay.json"
        run(args.explorer, "--weighted-replay", args.pilot, output, "--catalog", args.catalog)
        report = read(output)
        engine = verify_report(report, reference, args)
        verify_rejections(args, reference, folder)
        verification = {"status": "passed", "engine": engine, "cases": list(report["cases"]),
                        "seedRange": report["seedRange"], "rejected": ["stale revision", "catalog mismatch"]}
        if args.cli:
            verification["cli"] = verify_cli(args, report, engine, folder)
        print(json.dumps(verification, indent=2))


if __name__ == "__main__":
    main()
