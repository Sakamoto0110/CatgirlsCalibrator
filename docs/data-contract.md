# Neutral graph dataset contract

The application reads data/graph.json as catgirl.graph/1. The Python standard library normalizer reads the three original documents from data/source. Those files retain their original catalog keys, strings, lists, order and metadata.

Every JSON value has exactly one vertex in its source tree. The synthetic root contains three document domains. A contains edge links every composite to each immediate child. Object keys and array indexes are retained as source members. The pointer field uses RFC 6901 escaping and can locate the original JSON value. A scalar stores its original JSON type and value.

A graph vertex ID is a document name followed by a path of typed segments. Key segments use escaped member names. Arrays with authored string IDs use escaped IDs. Repeated IDs in a single array are disambiguated by a content hash and, for byte-equivalent records, an occurrence suffix. Their original identifiers remain intact. Array values without authored IDs use position within the source array. Reordering or inserting position-identified entries can change their IDs. The synthetic root has the ID dataset.

An edge carries directed endpoints, a type, a finite real weight and an optional qualifier. Neutral structural and declared-reference edges all have weight 1. The model accepts other types and finite weights for any endpoints. The normalizer emits references for explicit category membership, defaults, named lists, outfit slots and property rules, and template inputs. Field selectors and original declarations remain visible on the source vertices. Runtime selections, shared-color choices, combinations and aesthetic constraints stay in the authored declarations.

A dimension is a declared choice axis. The dataset includes catalog variables, outfit mode, outfit slots, outfit property definitions and prefab selection. Each axis lists the enumerated value vertices, selected source IDs, distinct cardinality and declaration count. Shared lists contribute to each consuming axis. For multi-select axes the count is the number of distinct IDs available for selection. Picker axes may also accept custom values. The sum of enumerated cardinalities describes available options across axes and makes no claim about the number of configurations.

## Integration with batch tools

Batch Sequencer can refer to the dataset by contract and SHA-256, and identify choices by axis vertex ID and option vertex ID. Persist the original source IDs and the dataset hash in sequence and history records. That allows a future importer to diagnose a changed catalog, an ambiguous authored ID, and a removed choice without silently reassigning a historical selection. Multiple choices can be represented as a list of option vertex IDs on one axis. A custom picker value can retain the original literal value beside the axis ID. Batch History can resolve these records through the same dataset contract. The graph model provides graph IDs and typed, weighted edges for future use by these integrations.

## Spatial representation

Layout begins with a fixed world box around the synthetic root. Each compound reserves room for its own marker, then partitions the remaining region along the longest axis. Sorted child IDs and their authored group labels determine order. Square roots of subtree leaf counts apportion the remaining volume. An inset gives each sibling an exclusive volume and child boxes are contained in their parent box.

Marker radius equals 0.19 times one plus the maximum number of structural edges from that vertex to a descendant. The choice of radius and the volume split depend only on the hierarchy. Non-hierarchical edge additions, camera movement and selection leave the positions intact. The renderer batches markers, edge segments and boundary lines into meshes. Deeper compound boundaries can be inspected by selection.

The traversal and spatial partition use explicit work lists. The test suite checks 128 hierarchical levels. Floating-point spacing sets the practical limit for deeply nested volumes.
