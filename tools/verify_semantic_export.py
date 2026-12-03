#!/usr/bin/env python3
"""Recompute the exported Catgirl additional edges from original declarations.

Usage:
    python verificacao_semantica.py EXPORT_DIRECTORY
    python verificacao_semantica.py EXPORT_DIRECTORY --output RESULT.json

Only the standard library is used. The export is read only. This reconstructs
the documented additional-edge policy independently; it does not execute the
producer, application, template renderer, or effective runtime state machine.
Structural integrity and source hashes are separate checks. Findings compare
source/target JSON pointers and edge types/qualifiers, not only edge counts.
"""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import sys


SOURCES = ("catalog", "outfits", "prefabs")
TEMPLATE = re.compile(r"\{\{([^{}]+)\}\}")
PROPERTY = re.compile(r"(?<!\{)\{([A-Za-z_][A-Za-z0-9_]*)\}(?!\})")


def pointer(parts):
    return "".join("/" + str(k).replace("~", "~0").replace("/", "~1") for k in parts)


def walk(value, path=()):
    yield path, value
    if isinstance(value, dict):
        for key, child in value.items():
            yield from walk(child, path + (key,))
    elif isinstance(value, list):
        for index, child in enumerate(value):
            yield from walk(child, path + (index,))


def verify(export_directory):
    def read(path):
        return json.loads((export_directory / path).read_text(encoding="utf-8-sig"))

    docs = {source: read("source/" + source + ".json") for source in SOURCES}
    catalog, outfits, prefabs = (docs[source] for source in SOURCES)
    nodes, edges = read("nodes.json"), read("edges.json")
    by_id = {node["id"]: node for node in nodes}
    by_pointer = {(node["source"], node["pointer"]): node for node in nodes}
    expected = set()
    problems = []

    def add(source, source_pointer, kind, target_source, target_pointer, qualifier=""):
        if ((source, source_pointer) not in by_pointer
                or (target_source, target_pointer) not in by_pointer):
            problems.append({"type": "missing_node_pointer", "source": source,
                             "source_pointer": source_pointer, "edge_type": kind,
                             "target_source": target_source, "target_pointer": target_pointer})
        expected.add((source, source_pointer, kind, target_source, target_pointer, qualifier))

    def domain(definition, source, prefix):
        shared = definition.get("list")
        if shared is None and isinstance(definition.get("options"), str):
            shared = definition["options"]
        if shared is not None:
            return "catalog", "/lists/" + shared, catalog["lists"][shared]
        return source, prefix + "/options", definition["options"]

    def choice(value_domain, value):
        source, prefix, options = value_domain
        matches = [index for index, option in enumerate(options)
                   if (option.get("id") if isinstance(option, dict) else option) == value]
        if len(matches) != 1:
            raise ValueError("Choice resolution is not unique: "
                             + repr((source, prefix, value, matches)))
        return source, prefix + "/" + str(matches[0])

    def value_reference(source, source_pointer, kind, value, value_domain):
        if isinstance(value, str) and value.startswith("@"):
            add(source, source_pointer, kind, "catalog", "/vars/" + value[1:], value)
        else:
            target_source, target_pointer = choice(value_domain, value)
            add(source, source_pointer, kind, target_source, target_pointer, str(value))

    def defaults(source, source_pointer, value, value_domain, kind="default"):
        if isinstance(value, list):
            for index, item in enumerate(value):
                value_reference(source, source_pointer + "/" + str(index), kind, item, value_domain)
        else:
            value_reference(source, source_pointer, kind, value, value_domain)

    variable_domains = {key: domain(value, "catalog", "/vars/" + key)
                        for key, value in catalog["vars"].items()}
    property_domains = {key: domain(value, "outfits", "/props/" + key)
                        for key, value in outfits["props"].items()}
    slot_domains = {key: ("outfits", "/slots/" + key + "/pieces", value["pieces"])
                    for key, value in outfits["slots"].items()}

    for key, variable in catalog["vars"].items():
        prefix = "/vars/" + key
        add("catalog", prefix + "/group", "member-of", "catalog",
            "/groups/" + str(catalog["groups"].index(variable["group"])), variable["group"])
        defaults("catalog", prefix + "/default", variable["default"], variable_domains[key])
        if isinstance(variable["options"], str):
            add("catalog", prefix + "/options", "uses-list", "catalog",
                "/lists/" + variable["options"], variable["options"])

    for key, prop in outfits["props"].items():
        prefix = "/props/" + key
        defaults("outfits", prefix + "/default", prop["default"], property_domains[key])
        if "list" in prop:
            add("outfits", prefix + "/list", "uses-list", "catalog", "/lists/" + prop["list"], prop["list"])

    for index, mode in enumerate(outfits["modes"]):
        for slot_index, slot in enumerate(mode["slots"]):
            add("outfits", f"/modes/{index}/slots/{slot_index}", "includes-slot", "outfits", "/slots/" + slot, slot)
        add("outfits", f"/modes/{index}/main", "main-slot", "outfits", "/slots/" + mode["main"], mode["main"])

    for key, value in outfits["defaults"].items():
        value_domain = ("outfits", "/modes", outfits["modes"]) if key == "mode" else slot_domains[key]
        defaults("outfits", "/defaults/" + key, value, value_domain)

    def property_config(prefix, properties):
        for key, config in properties.items():
            prop_pointer = prefix + "/props/" + key
            add("outfits", prop_pointer, "removes-property" if config is None else "uses-property",
                "outfits", "/props/" + key, key)
            if config is None:
                continue
            for index, value in enumerate(config.get("allow", [])):
                value_reference("outfits", prop_pointer + "/allow/" + str(index),
                                "allows-value", value, property_domains[key])
            for field in ("default", "fixed"):
                if field in config:
                    defaults("outfits", prop_pointer + "/" + field,
                             config[field], property_domains[key], field)

    property_checks = []
    effective_pairs = set()
    effective_occurrences = 0
    for key, slot in outfits["slots"].items():
        prefix = "/slots/" + key
        property_config(prefix, slot.get("props", {}))
        for index, piece in enumerate(slot["pieces"]):
            piece_pointer = prefix + "/pieces/" + str(index)
            property_config(piece_pointer, piece.get("props", {}))
            for cover_index, target in enumerate(piece.get("covers", [])):
                add("outfits", piece_pointer + "/covers/" + str(cover_index),
                    "covers-slot", "outfits", "/slots/" + target, target)
            if piece.get("legs"):
                add("outfits", piece_pointer + "/legs", "exposes-slot", "outfits", "/slots/legs", "legs")
            if piece.get("relaxed"):
                add("outfits", piece_pointer + "/relaxed", "selects-modesty", "outfits", "/modesty/relaxed", "relaxed")
            if "modestyProfile" in piece:
                profile = piece["modestyProfile"]
                add("outfits", piece_pointer + "/modestyProfile", "selects-modesty", "outfits",
                    "/modesty/" + profile.replace("~", "~0").replace("/", "~1"), profile)
            if piece.get("theme"):
                target_source, target_pointer = choice(variable_domains["theme"], piece["theme"])
                add("outfits", piece_pointer + "/theme", "requires-theme",
                    target_source, target_pointer, piece["theme"])

            effective = {prop: dict(config) for prop, config in slot.get("props", {}).items() if config is not None}
            for prop, config in piece.get("props", {}).items():
                if config is None:
                    effective.pop(prop, None)
                else:
                    effective[prop] = {**effective.get(prop, {}), **config}
            effective_occurrences += len(effective)
            effective_pairs.update((key, prop) for prop in effective)
            for prop in PROPERTY.findall(piece["en"]):
                add("outfits", piece_pointer + "/en", "piece-template-property", "outfits", "/props/" + prop, prop)
                property_checks.append({"source": "outfits#" + piece_pointer + "/en",
                                        "property": prop, "effective": prop in effective})

    for index, prefab in enumerate(prefabs["prefabs"]):
        prefix = "/prefabs/" + str(index)
        add("prefabs", prefix + "/category", "member-of", "prefabs",
            "/categories/" + str(prefabs["categories"].index(prefab["category"])), prefab["category"])
        for key, value in prefab.get("defaults", {}).items():
            value_domain = slot_domains["full"] if key == "outfit" else variable_domains[key]
            defaults("prefabs", prefix + "/defaults/" + key, value, value_domain, "prefab-default")

    fields, guards, template_references = [], [], []
    providers = {"pose": ("prefabs", "/prefabs"), "outfit": ("outfits", ""),
                 "outfitModesty": ("outfits", "/modesty")}
    for source, doc in docs.items():
        for path, value in walk(doc):
            if path[:1] == ("notes",) or not isinstance(value, str):
                continue
            source_pointer = pointer(path)
            for match in TEMPLATE.finditer(value):
                expression = match.group(1)
                tokens = expression[5:].split(",") if expression.startswith("list:") else [expression]
                for token in tokens:
                    base, separator, field = token.partition(".")
                    if base in catalog["blocks"]:
                        target = "catalog", "/blocks/" + base
                    elif base in catalog["vars"]:
                        target = "catalog", "/vars/" + base
                    elif base in providers:
                        target = providers[base]
                    else:
                        problems.append({"type": "unresolved_template_token", "source": source,
                                         "pointer": source_pointer, "token": token})
                        continue
                    add(source, source_pointer, "template-input", target[0], target[1], token)
                    template_references.append({"source": source + "#" + source_pointer, "token": token})
                    if separator:
                        value_domain = variable_domains[base]
                        fields.append({"source": source + "#" + source_pointer, "token": token,
                                       "all_options_have_field": all(field in option for option in value_domain[2]),
                                       "option_count": len(value_domain[2])})
            if "[cat:" in value:
                node = by_pointer.get((source, source_pointer), {})
                guards.append({"source": source + "#" + source_pointer,
                               "occurrences": value.count("[cat:"),
                               "node": node.get("id"), "text": value})
                add(source, source_pointer, "template-condition", "catalog", "/vars/species", "trait:cat")

    actual = set()
    indexed_additional = []
    for index, edge in enumerate(edges):
        if edge["type"] == "contains" or "provenance" in edge:
            continue
        source, target = by_id[edge["from"]], by_id[edge["to"]]
        actual.add((source["source"], source["pointer"], edge["type"],
                    target["source"], target["pointer"], edge["qualifier"]))
        indexed_additional.append((index, edge, source, target))

    missing, extra = sorted(expected - actual), sorted(actual - expected)
    guard_sources = {row["source"] for row in guards}
    exported_guard_sources = {source["source"] + "#" + source["pointer"]
                              for _, edge, source, _ in indexed_additional if edge["type"] == "template-condition"}
    for row in guards:
        row["exported"] = row["source"] in exported_guard_sources
    trace_specs = {
        ("default", "outfits", "/props/accent/default"),
        ("uses-property", "outfits", "/slots/full/props/accent"),
        ("removes-property", "outfits", "/slots/full/pieces/38/props/accent"),
        ("prefab-default", "prefabs", "/prefabs/0/defaults/outfit"),
        ("requires-theme", "outfits", "/slots/full/pieces/35/theme"),
        ("template-input", "catalog", "/blocks/character"),
        ("template-condition", "catalog", "/blocks/character"),
        ("template-condition", "outfits", "/props/hood/options/1/en"),
        ("template-condition", "prefabs", "/prefabs/3/pose"),
    }
    traces, dotted_example_added = [], False
    for index, edge, source, target in indexed_additional:
        selected = (edge["type"], source["source"], source["pointer"]) in trace_specs
        if edge["type"] == "template-input" and edge["qualifier"] == "focus.bg" and not dotted_example_added:
            selected, dotted_example_added = True, True
        if selected:
            row = {"edge_index": index, "type": edge["type"],
                   "source": source["source"] + "#" + source["pointer"], "source_type": source["type"],
                   "source_value_present": "value" in source,
                   "target": target["source"] + "#" + target["pointer"],
                   "target_id": target["id"], "target_sourceId": target["sourceId"],
                   "qualifier": edge["qualifier"], "weight": edge["weight"]}
            if "value" in source:
                row["source_value"] = source["value"]
            traces.append(row)

    return {
        "scope": "Independent comparison of explicit semantic edges; derived edges are verified separately.",
        "ok": not missing and not extra and not problems,
        "additional_edges_exported": len(actual),
        "additional_edge_records_exported": len(indexed_additional),
        "additional_edges_expected_under_documented_policy": len(expected),
        "missing_edges_under_policy": missing,
        "unexpected_edges_under_policy": extra,
        "source_or_resolution_problems": problems,
        "counts_expected": dict(sorted(Counter(edge[2] for edge in expected).items())),
        "all_piece_property_references_effective": all(row["effective"] for row in property_checks),
        "effective_property_references_checked": len(property_checks),
        "ineffective_piece_property_references": [row for row in property_checks if not row["effective"]],
        "effective_piece_property_occurrences": effective_occurrences,
        "distinct_slot_property_pairs": len(effective_pairs),
        "dotted_template_references": fields,
        "guards": guards,
        "guard_summary": {source: {
            "strings": sum(row["source"].startswith(source + "#") for row in guards),
            "occurrences": sum(row["occurrences"] for row in guards if row["source"].startswith(source + "#"))
        } for source in SOURCES},
        "guard_coverage": {
            "all_guard_source_strings": len(guard_sources),
            "exported_guard_source_strings": len(exported_guard_sources),
            "guard_source_strings_without_condition_edge": sorted(guard_sources - exported_guard_sources),
            "note": "Coverage is measured from the emitted edges for all three documents."
        },
        "template_references_checked": len(template_references),
        "uniform_edge_weights": dict(Counter(str(edge["weight"]) for edge in edges)),
        "trace_examples": traces,
        "limitations": [
            "Input syntax, hierarchy, hash integrity and uniqueness are separate structural audit responsibilities.",
            "The registered edge policy intentionally does not evaluate branches, effective state, locks or compatibility.",
            "Dotted fields are checked against all options here, but exported endpoints remain base variables.",
            "Effectiveness of piece properties is independently checked beyond the global-definition target policy.",
            "Edge indices and source JSON Pointers identify this archive, not durable cross-version edge identities."
        ]
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("export_directory", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.output and args.output.resolve().is_relative_to(args.export_directory.resolve()):
        parser.error("--output must be outside the read-only export directory")
    try:
        result = verify(args.export_directory)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        result = {"ok": False, "errors": [{"type": "input_or_resolution_failure", "message": str(exc)}]}
    output = json.dumps(result, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.write_text(output, encoding="utf-8")
    else:
        sys.stdout.write(output)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
