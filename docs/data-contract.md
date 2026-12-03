# Neutral graph dataset contract

The application reads data/graph.json as catgirl.graph/1. The Python standard library normalizer reads the three original documents from data/source. Those files retain their original catalog keys, strings, lists, order and metadata.

Every JSON value has exactly one vertex in its source tree. The synthetic root contains three document domains. A contains edge links every composite to each immediate child. Object keys and array indexes are retained as source members. The pointer field uses RFC 6901 escaping and can locate the original JSON value. A scalar stores its original JSON type and value.

A graph vertex ID is a document name followed by a path of typed segments. Key segments use escaped member names. Arrays with authored string IDs use escaped IDs. Repeated IDs in a single array are disambiguated by a content hash and, for byte-equivalent records, an occurrence suffix. Their original identifiers remain intact. Array values without authored IDs use position within the source array. Reordering or inserting position-identified entries can change their IDs. The synthetic root has the ID dataset.

The layout continuity file can declare additive annotations in an existing string array. Each declared string receives an `annotation:` segment with its UTF-8 SHA-256. The other array members retain their positional IDs indexed over their original sequence. JSON pointers and member indices still reflect the full source array in its authored order.

An edge carries directed endpoints, a type, a finite real weight and an optional qualifier. Neutral structural and declared-reference edges all have weight 1. The model accepts other types and finite weights for any endpoints. The normalizer emits references for explicit category membership, defaults, named lists, outfit slots and property rules, and template inputs. Field selectors and original declarations remain visible on the source vertices. A string in any of the three documents with a literal `[cat:` marker outside top-level notes points to `catalog#/k:vars/k:species` as `template-condition` with qualifier `trait:cat`. Duplicate `(from, to, type, qualifier)` records collapse to one edge. The marker associates a source scalar with an axis. Evaluating its branches is a later stage. Runtime selections, combinations and aesthetic constraints stay in the authored declarations.

## Semantic connectivity

The normalizer appends derived relations after the original structural and explicit semantic records. A derived edge carries a `provenance` object with `rule` set to `source-owner` and `declarations` containing canonical IDs of the explicit source fields. A `scope` ID identifies the registered axis when a rule names an axis independently of the target. The nearest registered choice or axis owns each projected declaration. The endpoint and relation type come from the resolved explicit edge. Ambiguous declarations stay in the explicit layer, and repeated contributions to one derived edge share its evidence list.

- Prefab defaults connect the prefab to its declared default choice. The qualifier names the default field, and the scope distinguishes consumers of a shared list.
- Slot and piece property rules connect their declaring slot or piece to the global property or specified value. For default, fixed and allowed values the qualifier names the property. A slot-level declaration remains scoped to the slot. The graph does not compute which slot defaults survive piece overrides.
- Mode membership, covering, exposure, modesty and theme rules retain their declared type and direction. Theme edges connect a piece to its named theme choice.
- Template inputs, local property tokens, and lexical condition markers connect the owner to the referenced provider, property, or axis. Branch evaluation and effective local property availability remain outside this projection.
- Shared-list declarations connect the consuming axis to the existing canonical domain. Defaults referencing another variable with `@name` retain their variable target.

Derived relations have the neutral layout weight `1.0` and carry no intensity score. The authored overlay keeps its own identity, provenance and optional intensity. Prefab defaults describe preset values. Compatibility and affinity have no automatic emission rules.

### Observed prefab co-occurrence

An undirected `co-occurrence` relation connects two distinct canonical options recorded as defaults on different axes of the **same prefab**. It uses sorted endpoint IDs and the qualifier `prefab-defaults`. Evidence from other prefabs joins that same record. Its absolute frequency counts distinct supporting prefabs and does not depend on category or ordering.

The `prefab-default-co-occurrence` provenance lists the original field declarations and the `coOccurrence` object. Each context records the axis for each endpoint and the supporting canonical prefab IDs. The applicability is `prefab-selected-unlocked`, reflecting the source rule for applying defaults. A theme-restricted full outfit contributes only when its exact required theme is recorded in the same prefab. The evidence carries that theme in `requiredTheme`. Missing, unresolved, ambiguous and indirect values add no observations. The producer compares resolved fields within each prefab and skips conflicting values on the same axis. Recorded associations express neither compatibility nor causality.

The inspector displays the frequency, conditions and prefab references. The 3D scene, direction filter and traversal handle these links as undirected. Layout weight and intensity retain the same policy as other derived edges.

A dimension is a declared choice axis. The dataset includes catalog variables, outfit mode, outfit slots, outfit property definitions and prefab selection. Each axis lists the enumerated value vertices, selected source IDs, distinct cardinality and declaration count. Shared lists contribute to each consuming axis. For multi-select axes the count is the number of distinct IDs available for selection. Picker axes may also accept custom values. The sum of enumerated cardinalities describes available options across axes and makes no claim about the number of configurations.

## Integration with batch tools

Batch Sequencer can refer to the dataset by contract and SHA-256, and identify choices by axis vertex ID and option vertex ID. Persist the original source IDs and the dataset hash in sequence and history records. That allows a future importer to diagnose a changed catalog, an ambiguous authored ID, and a removed choice without silently reassigning a historical selection. Multiple choices can be represented as a list of option vertex IDs on one axis. A custom picker value can retain the original literal value beside the axis ID. Batch History can resolve these records through the same dataset contract. The graph model provides graph IDs and typed, weighted edges for future use by these integrations.

## Spatial representation

The semantic view loads `data/mapa_macros_grafo.json` and checks its dataset digest, graph IDs, axis memberships, and option domains. The map classifies the dense structural scene for the inspector and filters. Selection and relation highlighting leave the presentation coordinates and camera unchanged. Colors and patterns retain a canonical domain and canonical options. The inspector shows the type, qualifier, endpoints and declaration pointers. Use the provenance filter to separate explicit, derived and authored links, and the existing neighborhood depth controls to highlight reachable semantic links over the scene. The `T` command follows the inspected link and deliberately focuses its endpoint.

The original containment tree is accessible from the inspector. Its structural layout begins with a fixed world box around the synthetic root. Each compound reserves room for its own marker, then partitions the remaining region along the longest axis. Sorted child IDs and their authored group labels determine order. Square roots of subtree leaf counts apportion the remaining volume. An inset gives each sibling an exclusive volume and child boxes are contained in their parent box.

Marker radius equals 0.19 times one plus the maximum number of structural edges from that vertex to a descendant. The choice of radius and the volume split depend only on the hierarchy. Non-hierarchical edge additions, camera movement and selection leave the positions intact. The structural layout is retained as a deterministic model and validated independently of the semantic regions.

The traversal and spatial partition use explicit work lists. The test suite checks 128 hierarchical levels. Floating-point spacing sets the practical limit for deeply nested volumes.
