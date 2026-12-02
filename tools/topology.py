"""Project resolved field relations onto their canonical owning entities."""

from collections import Counter, defaultdict
from itertools import combinations


OWNER_RELATIONS = frozenset({
    "uses-list", "includes-slot", "main-slot", "covers-slot", "exposes-slot",
    "selects-modesty", "requires-theme", "uses-property", "removes-property",
    "template-input", "template-condition", "piece-template-property",
})
PROPERTY_RULES = frozenset({"default", "fixed", "allows-value"})


def relation_key(edge):
    return tuple(edge[field] for field in ("from", "to", "type", "qualifier"))


def project_relations(index, dimensions, declarations, existing_keys):
    paths = {vertex: location for location, vertex in index.items()}
    axes = {dimension["name"]: dimension["vertex"] for dimension in dimensions}
    axis_ids = set(axes.values())
    owners = axis_ids.copy()
    owners.update(choice["vertex"] for axis in dimensions for choice in axis["choices"])
    canonical_owner = {}
    for (source, path), vertex in index.items():
        canonical_owner[vertex] = vertex if vertex in owners else canonical_owner.get(index.get((source, path[:-1])))

    # A declaration with multiple targets does not justify a canonical projection.
    targets = Counter((edge["from"], edge["type"], edge["qualifier"]) for edge in declarations)
    projections = {}
    for edge in declarations:
        witness, target, kind, qualifier = relation_key(edge)
        owner = canonical_owner[witness]
        if owner is None or owner in (witness, target) or targets[witness, kind, qualifier] != 1:
            continue
        source, path = paths[witness]
        _, owner_path = paths[owner]
        field = path[len(owner_path):]
        scope = None
        if kind == "prefab-default":
            if source != "prefabs" or len(field) != 2 or field[0] != "defaults":
                continue
            qualifier = field[1]
            scope = axes["outfits.slot.full" if qualifier == "outfit" else "catalog." + qualifier]
        elif kind in PROPERTY_RULES:
            if source == "outfits" and owner_path[:1] == ("slots",) and len(field) >= 3 and field[0] == "props":
                qualifier = field[1]
                scope = axes["outfits.property." + qualifier]
            elif kind != "default" or target not in axis_ids or not qualifier.startswith("@"):
                continue
        elif kind not in OWNER_RELATIONS:
            continue
        if kind == "requires-theme":
            scope = axes["catalog.theme"]
        key = owner, target, kind, qualifier
        if key in existing_keys:
            continue
        proof = projections.setdefault(key, {"rule": "source-owner", "declarations": []})
        if scope is not None:
            proof["scope"] = scope
        proof["declarations"].append(witness)

    for (owner, target, kind, qualifier), proof in projections.items():
        proof["declarations"] = sorted(set(proof["declarations"]))
        yield owner, target, kind, qualifier, proof


def prefab_co_occurrences(index, dimensions, outfits, projections):
    axes = {dimension["name"]: dimension["vertex"] for dimension in dimensions}
    choices = {axis["vertex"]: {choice["vertex"]: choice["sourceId"] for choice in axis["choices"]}
               for axis in dimensions}
    theme_axis = axes.get("catalog.theme")
    themed_outfits = {
        index["outfits", ("slots", "full", "pieces", i)]: piece["theme"]
        for i, piece in enumerate(outfits["slots"]["full"]["pieces"]) if "theme" in piece
    }
    rows = defaultdict(lambda: defaultdict(dict))
    for prefab, option, kind, _, proof in projections:
        if kind != "prefab-default":
            continue
        axis = proof["scope"]
        if option in choices[axis]:
            rows[prefab][axis][option] = proof["declarations"]

    associations = {}
    for prefab, fields in rows.items():
        # A single concrete value must be recorded for each participating axis.
        selection = {axis: next(iter(options.items())) for axis, options in fields.items() if len(options) == 1}
        theme = selection.get(theme_axis, (None, ()))[0]
        options = []
        for axis, (option, declarations) in selection.items():
            required_theme = None
            if option in themed_outfits:
                if theme is None or choices[theme_axis][theme] != themed_outfits[option]:
                    continue
                required_theme = theme
            options.append((option, axis, declarations, required_theme))

        # Compare only distinct fields in this authored row, never the vocabulary choices.
        for (a, axis_a, fields_a, theme_a), (b, axis_b, fields_b, theme_b) in combinations(sorted(options), 2):
            if a == b:
                continue
            witnesses, contexts = associations.setdefault((a, b), (set(), defaultdict(set)))
            contexts[axis_a, axis_b, theme_a or theme_b or ""].add(prefab)
            witnesses.update(fields_a)
            witnesses.update(fields_b)

    for (a, b), (witnesses, contexts) in sorted(associations.items()):
        records = []
        for (axis_a, axis_b, theme), prefabs in sorted(contexts.items()):
            context = {"fromAxis": axis_a, "toAxis": axis_b, "prefabs": sorted(prefabs)}
            if theme:
                context["requiredTheme"] = theme
            records.append(context)
        frequency = len(set().union(*contexts.values()))
        proof = {"rule": "prefab-default-co-occurrence", "declarations": sorted(witnesses), "coOccurrence": {
            "applicability": "prefab-selected-unlocked", "frequency": frequency, "contexts": records}}
        yield a, b, "co-occurrence", "prefab-defaults", proof, "undirected"
