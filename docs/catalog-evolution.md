# Catalog evolution and migration

## Sources and normalization

The authoritative inputs remain catalog.json, outfits.json and prefabs.json under data/source. The normalizer retains every JSON node and the declared relations from those documents. Running it with those three sources alone reproduces the existing snapshot byte for byte.

See [Catalog expansion 02](catalog-expansion-02.md) for the current handoff, scoped profile relations and validation results.

Use --extra <path> once per additional JSON document. Its unique filename stem becomes the document ID. An object with dimension set to true and an options array declares a discovered dimension. Options can be objects with string IDs or strings. Use --declarations <path> to supply additional dimensions and imported links explicitly. A dimension entry has vertex, optionDomain and name, with optional multiple and customEntries flags. An imported relation entry has from, to, type and optional qualifier. An option domain can be in a different document. Each choice retains the canonical graph ID from its authoritative list. Normalization visits the structural tree iteratively. JSON parsing, the length of stable paths and available resources determine practical depth.

The application takes --catalog <directory> with graph.json and either classification.json or the legacy mapa_macros_grafo.json. Launch with --overlay <file> to choose authored data, and --state <file> to choose the revision and layout ledger. The default ledger sits beside the overlay as catalog-revisions.json. For an isolated comparison, use the same explicit ledger and overlay for each revision in sequence. The original source documents are input only.

## Semantic classification

The catgirl.classification/1 format takes a macros array. Each macro has an id, a label and a subdomains object. A subdomain is either an array of canonical vertex IDs or an object with label and vertices. Configured anchors can identify a dimension, a group, a shared domain, or any other vertex. The viewer resolves each declared identifier in the active graph. Orphaned configuration mappings are counted. Unassigned dimensions appear under Unclassified axes, and the Unclassified command exposes source subtrees with no semantic classification.

A content object maps vertex IDs to arrays of opaque class strings. A descendant inherits the nearest declaration. An explicit empty list clears inheritance. Relation filters match the class on either endpoint. Classification values stay separate from intensities, imported weights and topology. Content strings are data and the application attaches no built-in semantics to any value.

## Identity, changes and placement

Object keys contribute an escaped canonical path segment. Array objects with unique authored string IDs use those IDs within their parent. Reordering them changes JSON Pointer offsets and preserves canonical vertex IDs. The normalizer falls back to positional identifiers for anonymous array members. Duplicate authored IDs use a content digest and an occurrence suffix. Position- and digest-based identities can change after a reorder or edit. Prefer unique authored IDs for revisable arrays and reference their exact canonical IDs. Review modified position-identified entities when migrating.

The ledger compares canonical IDs and semantic fingerprints. The fingerprint covers displayed scalar or authored metadata, direct child identity membership, and declared dimension options and flags. JSON Pointer offsets and ordering of stable option IDs are excluded. The Catalog revision changes view lists added, removed, modified and reinserted IDs separately. Semantic slots and positions are retained for compatibility with the revision ledger. An atomic ledger save refuses to overwrite a competing revision.

The connected scene packs the hierarchy into nested spherical volumes. Each branch uses the available interior of its parent, and its parent marker moves toward the volume center where the sphere has clearance. Cross-source relations guide branch orientation. The standard catalogs place Prefabs and Catalog above Outfits, with Scene25 above them when present. The opening camera fits the source volumes and Outfits aligns below their projected gap. F1 controls the spherical outlines, including selection and folded branches.

Sphere radii remain those of the structural layout. The nested volumes preserve space between markers in 3D. Markers at different depths can still overlap on screen. Catalogs with other source hierarchies use the same packing from the dataset root.

Launch with `--layout reference` to restore the historical structural positions and overview camera. Structural changes between catalog revisions can change the volume allocation. Semantic reclassification, selection, filtering, authored edits and traversal leave the active scene coordinates intact.

A revision can carry optional layout continuity hints. The normalizer reads
`layout-continuity.json` beside the source directory and embeds it in the graph's
`layout` member. Each hint maps a canonical vertex ID to the previous leaf count
used to allocate its share of its parent volume. Retain those proportions where
the parent's child membership is unchanged. Subdivide the edited child lists
within their own volumes, using current subtree sizes for the children. The
reference dataset hash identifies the revision used to derive the hints.

An optional `annotations` object maps a canonical string-array ID to its
new documentary strings. The normalizer retains their source pointers and
identifies the resulting leaves in `layout.annotationLeaves`. The arranger
places those leaves in the parent's reserved margin and retains the existing
subdivision and its weights.

The Explorer also reserves a margin volume for the `mirror-selfie-full`
subtree in the retained prefab collection. The new prefab and all its
descendants retain their graph identities, relations, and selection behavior.
The 104 existing prefab subtrees keep their previous placements. This
presentation rule applies in the Explorer's arranger and requires no changes
to the normalized catalog.

The ledger retains missing records and positions for later reinsertion. The authored overlay independently retains the original IDs and creation revision on unresolved links. It never matches by name or replaces an unresolved endpoint automatically. Open Issues to inspect the unresolved records and explicitly edit an endpoint if appropriate. Open retained catalogs with the same overlay to check recovery.

## Measuring growth

Run tools/synthetic_catalog.py to generate three related test revisions and three size samples. The data is synthetic and the growth is linear in authored entities and test relations. Run the Release application with --measure <directory>, --catalog <directory> and explicit test --overlay and --state paths. It records load stages, process memory, frame time, selection-to-frame latency and native framebuffer captures. The reproducible shape is in the evidence bundle. Frame time includes rendering, glFinish and buffer swap with vsync disabled. Selection-to-frame adds inspector reconstruction for the highest-degree imported vertex. Neither measurement represents physical GPU qualification.

Node selection draws filtered relations incident on the selected canonical vertex and the visible structural links to its immediate parent and children. Small hierarchies use a brighter 1.85-pixel stroke. Dense fans taper back to a 1.1-pixel stroke. Every incident record is eligible for drawing at any distance. Folded endpoints use their visible branch representatives. When folding maps both endpoints to the same representative, the original relation remains selectable in the inspector.

## Relation semantics

The overlay schema is in schemas/semantic-relations.schema.json. Legacy manual-link records load as association. The first successful edit or other save writes catgirl.manual-links/2 with the original stable IDs, endpoints, provenance and creation timestamps. Intensity remains absent on migrated values. An optional score of zero is meaningful and distinct from an absent score.

A compatible or requires assertion conflicts with an incompatible assertion in the same directional scope. Directed assertions apply to their ordered pair, and an undirected assertion applies to both orders. The detector displays both records and preserves all assertions. Other types remain declarations. A missing relation leaves the status unknown.

Color identifies relation type. Dashes mark incompatibilities, explicit requirements and property removals. Lexical template conditions remain solid. Optional intensity increases both stroke width and brightness. Scores above 0.75 can also add a narrow SDR halo, and the inspector displays the authored score. Imported graph weights retain their layout contract. Confidence would describe reliability and has no field in this schema.

Stroke width is measured in framebuffer pixels. Local overview edges widen slightly at close range. Edges fade near the camera and retain depth testing against opaque vertex surfaces. Distant overview bundles keep their density limits. Inspecting a relation isolates its path. The inspector names its direction, shows both canonical endpoints and draws arrows for directed relations. The per-node lists count filtered non-structural relations under the active provenance, domain, type, direction, intensity and content filters.
