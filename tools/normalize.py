"""Normalize the three authored documents into the neutral, lossless graph."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
import json
from pathlib import Path
import re
from urllib.parse import quote
from time import perf_counter

from topology import prefab_co_occurrences, project_relations


SOURCES = ("catalog", "outfits", "prefabs")
TEMPLATE = re.compile(r"\{\{(?:list:)?([A-Za-z0-9_.]+(?:,[A-Za-z0-9_.]+)*)\}\}")
LOCAL_PROPERTY = re.compile(r"(?<!\{)\{([A-Za-z0-9_]+)\}(?!\})")


def json_bytes(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"), allow_nan=False).encode("utf-8")


def unique_object(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("Duplicate JSON object member")
    return result


def pointer_segment(key):
    return str(key).replace("~", "~0").replace("/", "~1")


def branch_entries(value, annotations=()):
    if annotations and (not isinstance(value, list) or
                        not all(isinstance(child, str) for child in value) or
                        len(value) <= len(annotations) or
                        any(value.count(note) != 1 for note in annotations)):
        raise ValueError("An annotation must identify a unique string in an existing string array")
    if isinstance(value, dict):
        yield from ((key, child, "k:" + quote(key, safe="")) for key, child in value.items())
    elif isinstance(value, list):
        identifiers = Counter(
            child.get("id") for child in value if isinstance(child, dict)
            and isinstance(child.get("id"), str))
        duplicates = Counter()
        position = 0
        for index, child in enumerate(value):
            source_id = child.get("id") if isinstance(child, dict) else None
            if annotations and child in annotations:
                yield index, child, "annotation:" + sha256(child.encode("utf-8")).hexdigest()
                continue
            segment = "i:" + str(position)
            position += 1
            if isinstance(source_id, str):
                segment = "id:" + quote(source_id, safe="")
                if identifiers[source_id] > 1:
                    segment += ":" + sha256(json_bytes(child)).hexdigest()[:16]
                    duplicates[segment] += 1
                    if duplicates[segment] > 1:
                        segment += ":" + str(duplicates[segment])
            yield index, child, segment


def node_kind(source, path, value):
    if not path:
        return "domain"
    if len(path) == 1:
        return "subdomain"
    if len(path) == 2 and path[0] in ("vars", "props", "slots"):
        return "parameter"
    if path[0] in ("groups", "categories") and len(path) == 2:
        return "category"
    if isinstance(path[-1], int) or (
        isinstance(value, str) and path[0] in ("blocks", "modesty") and len(path) == 2
    ):
        return "value"
    return "property"


def label_for(key, value):
    if isinstance(value, dict):
        for field in ("pt", "label", "name", "id"):
            if isinstance(value.get(field), str) and value[field]:
                return value[field]
    if isinstance(key, int):
        if isinstance(value, str):
            return value
        return "Item " + str(key + 1)
    return str(key)


class GraphBuilder:
    def __init__(self, documents, annotations=None):
        self.documents = documents
        self.annotations = annotations or {}
        self.annotation_leaves = []
        self.nodes = [{"id": "dataset", "kind": "root", "label": "Cat Girl Studio",
                       "source": "", "pointer": "", "member": None, "type": "root",
                       "group": "", "sourceId": "", "depth": 0}]
        self.edges = []
        self.edge_keys = set()
        self.index = {}
        self.dimensions = []
        self.unresolved = []
        self.ambiguous = []

    def connect(self, start, end, kind, qualifier="", provenance=None, direction=None):
        relation = (start, end, kind, qualifier)
        if relation not in self.edge_keys:
            edge = {"from": start, "to": end, "type": kind, "weight": 1.0, "qualifier": qualifier}
            if provenance is not None:
                edge["provenance"] = provenance
            if direction is not None:
                edge["direction"] = direction
            self.edges.append(edge)
            self.edge_keys.add(relation)

    def add_document(self, source, document):
        pending = [((), source, document, source + "#", "dataset", "")]
        while pending:
            path, key, value, stable_id, parent, pointer = pending.pop()
            value_type = {dict: "object", list: "array", str: "string", bool: "boolean",
                          float: "number", int: "number", type(None): "null"}[type(value)]
            group = ""
            if isinstance(value, dict):
                group = value.get("group", value.get("category", ""))
                group = group if isinstance(group, str) else ""
            source_id = value.get("id", "") if isinstance(value, dict) else ""
            if not isinstance(source_id, str):
                source_id = ""
            node = {
                "id": stable_id, "kind": node_kind(source, path, value), "label": label_for(key, value),
                "source": source, "pointer": pointer, "member": key, "type": value_type,
                "group": group, "sourceId": source_id,
                "depth": len(path) + 1,
            }
            if value_type not in ("object", "array"):
                node["value"] = value
            self.index[source, path] = stable_id
            self.nodes.append(node)
            self.connect(parent, stable_id, "contains")
            annotations = self.annotations.get(stable_id, ())
            for member, child, segment in reversed(list(branch_entries(value, annotations))):
                child_id = stable_id + "/" + segment
                if segment.startswith("annotation:"):
                    self.annotation_leaves.append(child_id)
                pending.append((path + (member,), member, child, child_id,
                                stable_id, pointer + "/" + pointer_segment(member)))

    def reference(self, origin, destinations, kind, value, qualifier=""):
        origin_id = self.index[origin]
        targets = list(dict.fromkeys(self.index[p] for p in destinations if p in self.index))
        if not targets:
            self.unresolved.append({"from": origin_id, "type": kind, "reference": value})
        if len(targets) > 1:
            self.ambiguous.append({"from": origin_id, "type": kind, "reference": value,
                                   "candidates": targets})
        for target in targets:
            self.connect(origin_id, target, kind, qualifier or str(value))

    def dimension(self, source, path, values_source, values_path, values, name, *, multi=False, custom=False):
        choices = []
        for index, value in enumerate(values):
            choice_id = value["id"] if isinstance(value, dict) else value
            choices.append({"vertex": self.index[values_source, values_path + (index,)],
                            "sourceId": choice_id})
        self.dimensions.append({"vertex": self.index[source, path], "name": name,
                                "enumeratedCardinality": len({v["sourceId"] for v in choices}),
                                "declaredChoiceCount": len(choices), "multiple": multi,
                                "customEntries": custom, "choices": choices})
        return values, values_source, values_path

    def option_reference(self, origin, axis, value, kind):
        values, source, path = axis
        if isinstance(value, str) and value.startswith("@"):
            self.reference(origin, [("catalog", ("vars", value[1:]))], kind, value)
            return
        matches = [(source, path + (index,)) for index, entry in enumerate(values)
                   if (entry.get("id") if isinstance(entry, dict) else entry) == value]
        self.reference(origin, matches, kind, value)

    def add_declared_relations(self):
        catalog = self.documents["catalog"]
        outfits = self.documents["outfits"]
        prefabs = self.documents["prefabs"]
        variable_axes = {}
        property_axes = {}
        outfit_axes = {}
        for name, variable in catalog["vars"].items():
            path = ("vars", name)
            options = variable["options"]
            option_path = path + ("options",)
            if isinstance(options, str):
                option_path = ("lists", options)
                self.reference(("catalog", path + ("options",)), [("catalog", option_path)],
                               "uses-list", options)
                options = catalog["lists"][options]
            axis = self.dimension("catalog", path, "catalog", option_path, options,
                                  "catalog." + name, multi=variable.get("multi", False),
                                  custom=variable.get("picker", False))
            variable_axes[name] = axis
            group = variable["group"]
            self.reference(("catalog", path + ("group",)),
                           [("catalog", ("groups", i)) for i, v in enumerate(catalog["groups"]) if v == group],
                           "member-of", group)
            default = variable["default"]
            if isinstance(default, list):
                for i, value in enumerate(default):
                    self.option_reference(("catalog", path + ("default", i)), axis, value, "default")
            else:
                self.option_reference(("catalog", path + ("default",)), axis, default, "default")

        modes = self.dimension("outfits", ("modes",), "outfits", ("modes",), outfits["modes"], "outfits.mode")
        self.option_reference(("outfits", ("defaults", "mode")), modes, outfits["defaults"]["mode"], "default")
        for index, mode in enumerate(outfits["modes"]):
            for slot_index, slot in enumerate(mode["slots"]):
                self.reference(("outfits", ("modes", index, "slots", slot_index)),
                               [("outfits", ("slots", slot))], "includes-slot", slot)
            main = mode["main"]
            self.reference(("outfits", ("modes", index, "main")),
                           [("outfits", ("slots", main))], "main-slot", main)

        for name, prop in outfits["props"].items():
            path = ("props", name)
            if "list" in prop:
                list_name = prop["list"]
                values_source = "catalog"
                values_path = ("lists", list_name)
                values = catalog["lists"][list_name]
                self.reference(("outfits", path + ("list",)), [("catalog", values_path)], "uses-list", list_name)
            else:
                values_source = "outfits"
                values_path = path + ("options",)
                values = prop["options"]
            axis = self.dimension("outfits", path, values_source, values_path, values,
                                  "outfits.property." + name)
            property_axes[name] = axis
            self.option_reference(("outfits", path + ("default",)), axis, prop["default"], "default")

        for name, slot in outfits["slots"].items():
            path = ("slots", name)
            pieces = slot["pieces"]
            axis = self.dimension("outfits", path, "outfits", path + ("pieces",), pieces,
                                  "outfits.slot." + name)
            outfit_axes[name] = axis
            self.option_reference(("outfits", ("defaults", name)), axis, outfits["defaults"][name], "default")
            self.outfit_properties(path, slot.get("props", {}), property_axes)
            for index, piece in enumerate(pieces):
                piece_path = path + ("pieces", index)
                self.outfit_properties(piece_path, piece.get("props", {}), property_axes)
                for covered_index, covered in enumerate(piece.get("covers", [])):
                    self.reference(("outfits", piece_path + ("covers", covered_index)),
                                   [("outfits", ("slots", covered))], "covers-slot", covered)
                if "theme" in piece:
                    self.option_reference(("outfits", piece_path + ("theme",)),
                                          variable_axes["theme"], piece["theme"], "requires-theme")
                if piece.get("legs") is True:
                    self.reference(("outfits", piece_path + ("legs",)), [("outfits", ("slots", "legs"))],
                                   "exposes-slot", "legs")
                if piece.get("relaxed") is True:
                    self.reference(("outfits", piece_path + ("relaxed",)), [("outfits", ("modesty", "relaxed"))],
                                   "selects-modesty", "relaxed")
                if "modestyProfile" in piece:
                    profile = piece["modestyProfile"]
                    self.reference(("outfits", piece_path + ("modestyProfile",)), [("outfits", ("modesty", profile))],
                                   "selects-modesty", profile)

        self.dimension("prefabs", ("prefabs",), "prefabs", ("prefabs",), prefabs["prefabs"], "prefabs.selection")
        for index, prefab in enumerate(prefabs["prefabs"]):
            path = ("prefabs", index)
            category = prefab["category"]
            self.reference(("prefabs", path + ("category",)),
                           [("prefabs", ("categories", i)) for i, value in enumerate(prefabs["categories"])
                            if value == category], "member-of", category)
            for name, value in prefab["defaults"].items():
                axis = outfit_axes["full"] if name == "outfit" else variable_axes[name]
                self.option_reference(("prefabs", path + ("defaults", name)), axis, value, "prefab-default")

        for (source, path), node_id in self.index.items():
            if source not in SOURCES or not path or path[0] == "notes":
                continue
            value = self.documents[source]
            for member in path:
                value = value[member]
            if isinstance(value, str):
                self.template_dependencies(source, path, value, catalog, outfits)

    def outfit_properties(self, path, overrides, axes):
        for name, rule in overrides.items():
            origin = path + ("props", name)
            self.reference(("outfits", origin), [("outfits", ("props", name))],
                           "removes-property" if rule is None else "uses-property", name)
            if isinstance(rule, dict):
                for field in ("default", "fixed"):
                    if field in rule:
                        self.option_reference(("outfits", origin + (field,)), axes[name], rule[field], field)
                for index, option in enumerate(rule.get("allow", [])):
                    self.option_reference(("outfits", origin + ("allow", index)), axes[name], option, "allows-value")

    def template_dependencies(self, source, path, text, catalog, outfits):
        providers = {"pose": ("prefabs", ("prefabs",)), "outfit": ("outfits", ()),
                     "outfitModesty": ("outfits", ("modesty",))}
        for match in TEMPLATE.finditer(text):
            for token in match[1].split(","):
                name = token.split(".", 1)[0]
                if name in catalog["blocks"]:
                    target = ("catalog", ("blocks", name))
                elif name in catalog["vars"]:
                    target = ("catalog", ("vars", name))
                else:
                    target = providers.get(name)
                self.reference((source, path), [target] if target else [], "template-input", token)
        if source == "outfits" and len(path) == 5 and path[0] == "slots" and path[-1] == "en":
            for name in LOCAL_PROPERTY.findall(text):
                self.reference((source, path), [("outfits", ("props", name))], "piece-template-property", name)
        if "[cat:" in text:
            self.reference((source, path), [("catalog", ("vars", "species"))],
                           "template-condition", "trait:cat")

    def add_extensions(self, declarations):
        # Explicit declarations take precedence over discovery for the same axis.
        locations = {node_id: location for location, node_id in self.index.items()}
        occupied = {axis["vertex"] for axis in self.dimensions}
        names = {axis["name"] for axis in self.dimensions}

        def get(location):
            source, path = location
            value = self.documents[source]
            for member in path:
                value = value[member]
            return value

        def add_axis(axis_id, domain_id, name, multiple=False, custom=False):
            if axis_id in occupied or name in names:
                raise ValueError(f"Duplicate dimension declaration: {name}")
            axis_source, axis_path = locations[axis_id]
            values_source, values_path = locations[domain_id]
            values = get((values_source, values_path))
            if not isinstance(values, list) or not all(
                isinstance(row.get("id") if isinstance(row, dict) else row, str)
                for row in values
            ):
                raise ValueError(f"Dimension options require string IDs: {name}")
            if type(multiple) is not bool or type(custom) is not bool:
                raise ValueError(f"Invalid dimension flags: {name}")
            self.dimension(axis_source, axis_path, values_source, values_path, values, name,
                           multi=multiple, custom=custom)
            self.dimensions[-1]["optionDomain"] = domain_id
            occupied.add(axis_id)
            names.add(name)

        for axis in declarations.get("dimensions", []):
            add_axis(axis["vertex"], axis["optionDomain"], axis["name"],
                     axis.get("multiple", False), axis.get("customEntries", False))

        # Inspect only objects already visited by normalization. A dimension is
        # declared by a marker and an options array, independent of folder names.
        stack = [(source, (), doc) for source, doc in self.documents.items()]
        while stack:
            source, path, value = stack.pop()
            if isinstance(value, dict) and value.get("dimension") is True:
                axis_id = self.index[source, path]
                if axis_id not in occupied:
                    add_axis(axis_id, self.index[source, path + ("options",)], axis_id,
                             value.get("multiple", False), value.get("customEntries", False))
            for key, child, _ in branch_entries(value):
                if isinstance(child, (dict, list)):
                    stack.append((source, path + (key,), child))

        for edge in declarations.get("relations", []):
            start, end, kind = edge["from"], edge["to"], edge["type"]
            if (start not in locations and start != "dataset") or (end not in locations and end != "dataset"):
                raise ValueError("Unknown imported relation endpoint")
            if not isinstance(kind, str) or not kind or kind == "contains":
                raise ValueError("Invalid imported relation type")
            qualifier = edge.get("qualifier", "")
            if not isinstance(qualifier, str):
                raise ValueError("Invalid imported relation qualifier")
            self.connect(start, end, kind, qualifier)

    def validate(self, provenance):
        vertices = {node["id"]: node for node in self.nodes}
        if len(vertices) != len(self.nodes):
            raise ValueError("Non-unique vertex IDs")
        children = defaultdict(list)
        predecessors = Counter()
        for edge in self.edges:
            start, end = edge["from"], edge["to"]
            if start not in vertices or end not in vertices:
                raise ValueError("Invalid edge endpoint")
            if edge["type"] == "contains":
                children[start].append(end)
                predecessors[end] += 1
        if predecessors.get("dataset", 0) or any(predecessors[key] != 1 for key in vertices if key != "dataset"):
            raise ValueError("Every non-root vertex must have one hierarchical parent")
        seen = set()
        walk = ["dataset"]
        while walk:
            vertex = walk.pop()
            if vertex in seen:
                raise ValueError("Cycle in hierarchical edges")
            seen.add(vertex)
            for child in children[vertex]:
                if vertices[child]["depth"] != vertices[vertex]["depth"] + 1:
                    raise ValueError("Incorrect depth on hierarchical edge")
                walk.append(child)
        if seen != set(vertices):
            raise ValueError("Unreachable vertex")
        source_coverage = {}
        for source in self.documents:
            start = self.index[source, ()]
            pending = [start]
            order = []
            while pending:
                current = pending.pop()
                order.append(current)
                pending.extend(children[current])
            restored = {}
            for vertex in reversed(order):
                node = vertices[vertex]
                if node["type"] == "object":
                    restored[vertex] = {vertices[child]["member"]: restored.pop(child) for child in children[vertex]}
                elif node["type"] == "array":
                    restored[vertex] = [restored.pop(child) for child in children[vertex]]
                else:
                    restored[vertex] = node["value"]
            if json_bytes(restored[start]) != json_bytes(self.documents[source]):
                raise ValueError(f"Normalized graph does not round-trip {source}")
            source_coverage[source] = {"vertices": len(order), "roundTrip": True, **provenance[source]}
        edge_types = Counter(edge["type"] for edge in self.edges)
        derived = sum("provenance" in edge for edge in self.edges)
        dimensions = [d["enumeratedCardinality"] for d in self.dimensions]
        return {
            "status": "passed",
            "vertices": len(vertices), "edges": len(self.edges), "structuralEdges": edge_types["contains"],
            "declaredReferenceEdges": len(self.edges) - edge_types["contains"] - derived,
            "derivedReferenceEdges": derived,
            "coOccurrenceEdges": edge_types["co-occurrence"],
            "edgeTypes": dict(sorted(edge_types.items())),
            "vertexKinds": dict(sorted(Counter(node["kind"] for node in vertices.values()).items())),
            "dimensions": len(dimensions), "enumeratedCardinalitySum": sum(dimensions),
            "maxDimensionCardinality": max(dimensions), "maximumDepth": max(n["depth"] for n in vertices.values()),
            "sources": source_coverage, "ambiguousReferences": self.ambiguous,
            "unresolvedReferences": self.unresolved,
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path("data/source"))
    parser.add_argument("--extra", type=Path, action="append", default=[], help="Additional source document")
    parser.add_argument("--declarations", type=Path, help="Explicit extension axes and imported relations")
    parser.add_argument("--output", type=Path, default=Path("data/graph.json"))
    parser.add_argument("--evidence", type=Path, default=Path("evidence/dataset-validation.json"))
    parser.add_argument("--timings", type=Path, help="Write phase timings separately from the dataset")
    args = parser.parse_args()
    start = phase = perf_counter()
    timings = {}

    def lap(name):
        nonlocal phase
        now = perf_counter()
        timings[name] = (now - phase) * 1000
        phase = now

    documents, provenance = {}, {}
    paths = {name: args.source / (name + ".json") for name in SOURCES}
    for extra in args.extra:
        name = extra.stem
        if not re.fullmatch(r"[A-Za-z0-9_-]+", name) or name in paths:
            parser.error(f"Additional document must have a unique ASCII identifier: {name}")
        paths[name] = extra
    for source, file in paths.items():
        raw = file.read_bytes()
        documents[source] = json.loads(raw, object_pairs_hook=unique_object)
        provenance[source] = {"sha256": sha256(raw).hexdigest(), "bytes": len(raw)}
    lap("readSourcesMs")
    layout_path = args.source.parent / "layout-continuity.json"
    layout = json.loads(layout_path.read_bytes(), object_pairs_hook=unique_object) if layout_path.is_file() else None
    annotations = layout.pop("annotations", {}) if layout is not None else {}
    if not isinstance(annotations, dict) or any(
            not isinstance(notes, list) or not notes or
            any(not isinstance(note, str) or not note for note in notes) or len(set(notes)) != len(notes)
            for notes in annotations.values()):
        raise ValueError("Invalid layout annotation declarations")
    graph = GraphBuilder(documents, annotations)
    for source, document in documents.items():
        graph.add_document(source, document)
    lap("hierarchyAndIndexMs")
    declaration_start = len(graph.edges)
    graph.add_declared_relations()
    declarations_to_project = graph.edges[declaration_start:]
    declarations = json.loads(args.declarations.read_bytes(), object_pairs_hook=unique_object) if args.declarations else {}
    graph.add_extensions(declarations)
    projections = list(project_relations(graph.index, graph.dimensions, declarations_to_project, graph.edge_keys))
    for projection in projections:
        graph.connect(*projection)
    for association in prefab_co_occurrences(graph.index, graph.dimensions, documents["outfits"], projections):
        graph.connect(*association)
    lap("relationsAndDimensionsMs")
    evidence = graph.validate(provenance)
    lap("roundTripValidationMs")
    dataset = {"contract": "catgirl.graph/1", "root": "dataset", "vertices": graph.nodes,
               "edges": graph.edges, "dimensions": graph.dimensions,
               "sources": provenance, "statistics": {
                   name: evidence[name] for name in ("vertices", "edges", "dimensions", "maximumDepth",
                                                    "enumeratedCardinalitySum")}}
    if layout is not None:
        counts = layout.get("leafCounts")
        vertices = set(graph.index.values())
        if (not isinstance(counts, dict) or not re.fullmatch(r"[0-9a-f]{64}", layout.get("referenceDatasetSha256", ""))
                or any(vertex not in vertices or type(count) is not int or count < 1
                       for vertex, count in counts.items())):
            raise ValueError("Invalid canonical layout continuity hints")
        if len(graph.annotation_leaves) != sum(len(notes) for notes in annotations.values()):
            raise ValueError("Unresolved layout annotation declarations")
        if graph.annotation_leaves:
            layout["annotationLeaves"] = sorted(layout.get("annotationLeaves", []) + graph.annotation_leaves)
        dataset["layout"] = layout
    encoded = json_bytes(dataset) + b"\n"
    evidence["datasetSha256"] = sha256(encoded).hexdigest()
    args.evidence.write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    args.output.write_bytes(encoded)
    lap("serializationAndWriteMs")
    timings["totalMs"] = (perf_counter() - start) * 1000
    if args.timings:
        args.timings.write_bytes(json_bytes(timings) + b"\n")
    print(json.dumps(dataset["statistics"], sort_keys=True))
    print(f"Unresolved references: {len(graph.unresolved)}. Ambiguous declarations: {len(graph.ambiguous)}.")


if __name__ == "__main__":
    main()
