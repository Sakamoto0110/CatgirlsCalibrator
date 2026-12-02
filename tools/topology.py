"""Project resolved field relations onto their canonical owning entities."""

from collections import Counter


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
