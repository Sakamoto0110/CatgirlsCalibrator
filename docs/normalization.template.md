# Cat Girl Graph Explorer normalization audit

This export describes the stored `catgirl.graph/1` graph at repository commit `__COMMIT__`. The producer is `tools/normalize.py` with SHA-256 `__NORMALIZER_SHA__`. It reads the three specified JSON files in catalog, outfits, prefabs order and uses `tools/topology.py` for the derived layer. The export took its node, edge and dimension records from the stored `data/graph.json`.

__REGENERATION__

__HISTORICAL_TABLE__

## Nodes and provenance

The normalizer creates a vertex for every JSON value reached from each document root. Objects, arrays, their direct children and scalar contents are present as vertices. Fields such as `id`, `label`, `group`, `category` and notes are part of this traversal. An object or array has children instead of a copy of the entire original object in its `value` field. Scalars, including explicit JSON null, have a `value` field. The synthetic vertex `__ROOT__` has no authored JSON source.

All exported node properties are stored fields. `source` is the input filename stem. `pointer` is an RFC 6901 JSON Pointer, with the empty string locating a document root. `member` is the JSON object key or zero-based array index, with the source stem on each document root. `sourceId` copies an object's authored `id` when present and otherwise defaults to an empty string. `group` copies an object's string `group`, with `category` as the fallback when `group` is absent. A non-string result is represented as an empty string. The original values of those fields remain in child vertices.

The first nonempty string field among `pt`, `label`, `name` and `id` supplies an object's display label. Otherwise the label is its member name, its string content for a string array member, or `Item N` for other array members. `kind` is a traversal classification. Document roots are domains, first-level entries are subdomains, and second-level entries under `vars`, `props` and `slots` are parameters. Entries under `groups` and `categories` at the second level are categories. Other array members and second-level strings under `blocks` and `modesty` are values. Remaining entries are properties. `type` independently identifies the JSON value type or the synthetic root. Depth begins at zero and increases on every hierarchy edge.

__NODE_TABLE__

## ID scope and stability

A document root ID consists of its source stem followed by `#`. An object member appends `/k:` and its URL-escaped key. An array position without a string-authored object ID appends `/i:` and the zero-based index. An array object with a string-authored ID appends `/id:` and that URL-escaped ID. Path segments include the ancestor scope. Identical authored IDs in different arrays or files therefore produce distinct vertex IDs.

For repetitions inside one array, all records sharing that ID gain a colon and the first 16 hexadecimal characters of the record's SHA-256. That digest is computed over compact UTF-8 JSON with sorted object keys and unescaped Unicode. If records share the resulting segment, the second and later occurrences gain a one-based occurrence suffix such as `:2`. Duplicate keys in a JSON object are rejected on input, and collisions in the resulting vertex IDs are rejected during graph validation.

Within this snapshot, the independent scan of all three source trees found __SAME_ARRAY__ same-array ID repeat groups. The manifest records counts of reused string-authored IDs across different arrays within each source. A unique authored ID retains its vertex ID after reordering within the same array or editing its display text, as long as its ancestor ID and authored ID remain the same. Its JSON Pointer index can move. Position-based IDs can refer to different values after reordering or insertion. A repeated record's generated segment can change after a content edit, after entering or leaving a duplicated group, or when the occurrence order of identical records changes. Descendant IDs follow the ancestor IDs.

## What an enumerated dimension represents

The normalizer counts a dimension each time it explicitly registers a choice axis through `GraphBuilder.dimension`. A dimension is an axis over declared options. The graph stores node kinds and the option records independently. The existing `vertex` field is the stored dimension identifier and points to the axis's node ID. Outfit mode and prefab selection are array-level selectors. Each outfit property axis represents a global definition. An outfit slot axis represents that slot's selection of pieces. A catalog variable can own its options or borrow a named list.

__AXIS_TABLE__

`choices` preserves each option occurrence in declaration order. Each choice retains its graph vertex ID and authored `sourceId` or literal value. `declaredChoiceCount` counts occurrences. `enumeratedCardinality` counts distinct source IDs within the axis, so a shared list contributes separately to each axis that references it. `multiple` and `customEntries` are copied only from catalog variable `multi` and `picker`, respectively. The other registrations use false defaults. Neither flag expands the cardinality. The 70 entries accordingly count choice axes, including two multi-select axes and two custom-entry axes. Shared-list definitions, applied overrides, uses of a variable in text, individual pieces and per-character or per-outfit instances add no independent dimension beyond those registrations.

The `auditDerived` object in each dimension is an export annotation. `axisOrigin` and `axisNodeKind` come from joining the axis vertex to its node. `category` and `inclusionRule` identify the corresponding registration branch by that node's source and pointer. `optionDomain` identifies the collection that contains the stored choice vertices. For a shared domain, the export follows the stored `uses-list` edge from the variable's `options` or property definition's `list` declaration.

The related edge indices are zero-based offsets into `edges.json`. The exporter includes an explicit edge if its declaration is within the axis subtree, if it targets the axis, if it targets a choice of a non-shared axis, or if its declaration is a slot or piece override of that particular outfit property. For a derived edge it includes the axis named directly as an endpoint or in the provenance scope. Shared list choice endpoints alone do not imply ownership by every borrowing axis. The condition subset consists of stored `includes-slot`, `main-slot`, `covers-slot`, `exposes-slot`, `requires-theme`, `selects-modesty`, `template-condition`, `uses-property`, `removes-property`, `allows-value` and `fixed` edges from the related list. The authored-field locations point to existing variable `multi`, `picker`, `identity` and option `slot` nodes where present. These are scoped inspection aids. An empty `conditionRelatedEdgeIndices` list provides no evidence of unconditional availability. Effective conditions require separate evaluation.

## Edge records and counting

Every edge has `from`, `to`, `type`, `qualifier` and `weight`. Direction is represented by the ordered endpoint fields. For `contains` edges the direction is parent to direct child, including synthetic root to document root. Explicit semantic edges point from the declaration's vertex to the resolved target. To find those declarations, join `from` to the node's `source` and `pointer`. Derived edges append a `provenance` object, which records the `source-owner` rule, source field vertex IDs in `declarations`, and an optional registered axis ID in `scope`. They connect the declaration's nearest registered axis or choice to the same resolved endpoint using the same type. Qualifiers retain the source ID, list name, token or marker. Scoped prefab defaults and outfit property values use the field or property name on the derived record. Weight is the literal `1.0` on each graph edge and carries no authored score, strength or probability.

Edges of type `co-occurrence` add `direction: "undirected"` and store two distinct option IDs in canonical order. The `prefab-default-co-occurrence` provenance lists the source declarations and records `coOccurrence.frequency` as the number of distinct prefab IDs across its contexts. Each context binds the endpoint axes, the supporting prefab IDs, and a required theme when one is recorded for a theme-restricted outfit. The producer examines concrete defaults within each individual prefab. Applicability is limited to a selected prefab with both fields unlocked. Missing or inferred choices add no evidence.

`contains` is the whole hierarchy class. Every other type contributes to the additional-edge count. The producer deduplicates by the exact tuple `(from, to, type, qualifier)`. Distinct qualifiers can retain multiple edges for the same endpoint pair. Repeated identical tokens in one source scalar can collapse to one edge. The schema stores no edge ID, separate direction field, executable condition or predicate, character offset, occurrence number, or separately attributable weight. The array position is a reference within this archive, not a persistent edge identity.

__EDGE_TABLE__

| Emission rule | Type |
| --- | --- |
| Each direct child in source traversal, including the document roots | `contains` |
| Catalog variable `group` and prefab `category` strings resolve by equality to entries in `/groups` and `/categories`, respectively | `member-of` |
| String-valued catalog variable `options` and outfit property `list` point at the named entry of catalog `/lists` | `uses-list` |
| Catalog defaults, outfit mode and slot defaults, global outfit-property defaults and slot or piece property `default` override fields point to their axis choice or variable | `default` |
| Each outfit mode `slots` entry and `main` value point to the named outfit slot | `includes-slot` and `main-slot` |
| Every authored slot or piece `props` override points at the global property definition. A JSON null override represents removal | `uses-property` for non-null and `removes-property` for null |
| Each item of an override `allow` array and each `fixed` field are resolved through the global property's axis | `allows-value` and `fixed`. The `fixed` path is implemented and emits no records in this snapshot |
| A piece `covers` list entry names a slot. A true `legs` flag points to the `legs` slot. A true `relaxed` flag or an explicit `modestyProfile` references its declared profile under outfit `/modesty` | `covers-slot`, `exposes-slot` and `selects-modesty` |
| A piece with a `theme` field points to a choice of the catalog `theme` axis | `requires-theme` |
| A prefab default named `outfit` resolves through the outfit `full` slot. Other default names resolve through the matching catalog variable | `prefab-default` |
| A recognized double-brace token in a source string resolves to a block, variable or provider | `template-input` |
| A single-brace token in the recognized outfit piece English text path resolves to a global outfit property | `piece-template-property` |
| A string in catalog, outfits, or prefabs, outside top-level notes, containing the literal `[cat:` points at catalog `/vars/species` with qualifier `trait:cat` | `template-condition` |

### Defaults, declared rules and shared lists

An option reference resolves by exact equality with its choice's authored `id` or literal value. For array-valued catalog defaults, each entry resolves separately. A reference of the form `@name` targets catalog `/vars/name` rather than one of that variable's values. The shared list comes from catalog `/lists`, including when named by outfits. Mode membership, covering, exposure, themes, removals, allowed values and fixed values are modeled as declared links. The tool retains slot defaults and piece overrides at their original locations and does not merge them into an effective outfit state. A piece's local template token always points at the global property definition even where a particular slot or piece removes that property. Authored option `slot` fields are available as nodes. The normalizer does not emit a pairwise exclusion graph from them.

### Templates and provider targets

The template scanner examines strings across the source tree while skipping the top-level notes subtree. `{{token}}` and `{{list:a,b}}` use ASCII identifiers consisting of letters, digits, underscores or dots, without inter-token spaces. Each comma-delimited capture is resolved separately. For a dotted reference such as `focus.bg`, the full token is retained as qualifier and its head names the block or variable that becomes the target. Catalog blocks take precedence over catalog variables, followed by three provider aliases. `pose` points to prefab `/prefabs`, `outfit` points to the outfits document root, and `outfitModesty` points to outfit `/modesty`. These aliases resolve to existing authored vertices. The synthetic top-level root is the one added structural vertex.

For single-brace tokens, the implemented path filter is the outfits source, five pointer segments beginning with `slots` and ending with `en`. The scanner recognizes ASCII letters, digits and underscores in a single-brace spelling and excludes double-brace matches. The `[cat:` test covers strings in all three documents, skips top-level notes, and emits one edge per distinct origin and qualifier. It records a lexical marker and does not parse alternatives or evaluate the species trait. Template rendering, the exact output of variable-member access, effective inheritance and runtime condition truth are outside this representation. The strings needed to inspect those declarations remain in the graph and input files.

### Unresolved and ambiguous declarations

After looking up candidate pointers, `reference` keeps only targets indexed in the source graph and deduplicates target IDs. It records an unresolved declaration and emits no edge if there are zero targets. If more than one remains, it records the candidates and emits an edge to each. These diagnostic arrays are written to the normalizer's separate evidence document. The structural validation still runs in those cases, and its passed status alone would not guarantee complete reference resolution. Some missing schema keys or shared list names instead fail via a direct dictionary lookup before that diagnostic. The verified regeneration reported __UNRESOLVED__ unresolved and __AMBIGUOUS__ ambiguous declarations.

## Implemented behavior and documented intent

The exported snapshot and regenerated diagnostics verify the producer's syntax, graph structure and reference resolution under its current rules. The documented downstream integration with Batch Sequencer and Batch History is a contract for future consumers and is not executed during normalization. Any evaluation of effective Catgirl Studio state, runtime ordering or precedence, actual template expansion, implicit compatibility, reachability of combinations and occurrence-level provenance would require additional implementation or evidence. This audit adds inspector metadata only to `dimensions.json`. The node records, edge records, and the original fields of each dimension are reproduced as stored.

The manifest lists SHA-256 digests of the other seven files. The content of each source member is the exact original file used by the current snapshot. The manifest intentionally omits a self-digest.
