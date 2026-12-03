# Experimental scene contract

The experimental worktree consumes the definitive Studio 2.5.1 handoff from
`03efc50f9bf8c3fcff25792d973a350a910c9126`. The four authoritative JSON
files are staged byte for byte. The [shared Studio contract](studio-2.5.1-contract.md)
records the revision, option IDs and consumer behavior. The compiler builds
an isolated graph and manifest from the three core files and
[scene25.json](../data/scene25.json). The catalog schema is still
`catgirl.scene-catalog/1`.

## Wire format

[SceneDraft schema](../schemas/scene-draft.schema.json) defines the
`catgirl.scene-draft/1` document. `catalogRef` is `sha256:` followed by
the SHA-256 of UTF-8 lines sorted by file name in ordinal order. Each line is
`name=lowercase-sha256\n`. The four names are `catalog.json`, `outfits.json`,
`prefabs.json` and `scene25.json`.

Evaluation and queries accept the known original 2.5 reference and rebase
it in memory. The CLI's `rebase` command emits a document with only
`catalogRef` updated. Unknown references remain unresolved. Rebase leaves
selections, locks, aliases, interaction IDs and responses, extensions and
legacy input intact. It makes no writes to the supplied document or link
overlay.

The keys of `characters` are immutable IDs. `activeCharacterIds` determines
order and count. Matching a literal ID takes precedence over matching aliases.
Alias lookup trims ASCII space, tab, CR and LF and folds ASCII A–Z. Multiple
matches require disambiguation. References in supported Studio fixtures are
arrays of asset paths associated with their owner. Legacy reference metadata
can be retained even when a downstream consumer cannot map it.

Serialized selections use catalog option IDs in their own fields. A garment ID
is scoped by its outfit slot. The Explorer's projection resolves these to full
canonical graph IDs, with independent owner IDs. Shared colors point to the
same original canonical vertices. Locks may use Studio's existing field keys
such as `hairColor` and `outfit.top.fabric`. The Explorer also accepts the
equivalent `attributes.hairColor` and `outfit.slots.top.properties.fabric` paths.

`action.retainedAction2` is keyed by the original action ID. Each interaction
owns its response and `retainedResponses`, keyed by the original type ID.
Suspension preserves the original objects and does not retarget any relation.
Removal reports the IDs of relationships that lost an endpoint. Scene presets
remap local roles into new caller-supplied IDs and only fill untouched,
unlocked scene fields. The model validates a configurable resource budget,
separate from the Studio's two-active-character editing policy.

## Effective state and query coverage

Evaluation produces effective scene attributes, active actors and sparse
effective interactions, plus named field states and diagnostics. It reuses the
2.0 wardrobe evaluator per actor. It applies declared requirements and
resource claims. Multiple claims produce a conflict and remove the affected
effective action, interaction or response with no automatic winner.

The eight new morphology dimensions are independent, single-choice fields
under each actor's attributes. Selected values resolve to their own
canonical option IDs. An omitted value and `notset` both contribute no
body fragment. An explicit `notset` remains selectable, lockable and
copyable as a raw value. Selective copy uses `notset` when the source has
no value for a selected scene-only field. `height`, `build` and
`proportions` use the Studio's contextual `sceneText` fragments when
available. Rendering style, outfit and aesthetic associations add no
mandatory morphology constraints.

The compatible one-actor legacy path stays effective until a new morphology
axis is explicitly set. Clearing the last such axis restores that path if
the saved compatibility flag is still set. The original input is kept
under `legacy.source`.

Contextual application follows Studio Core for scene and participant targets,
coastal and pool options, lighting of empty plain backgrounds, accent use,
seated camera framing and mascot crops. Pose contact and frame placement
are reported independently of posture. Eye closure and the streaming prop
can make their contextual contributions dormant. The projection exposes
these applicability decisions and body fragments. Studio owns actual
prompt rendering, fallback prose and template substitution.

The CLI query uses the existing incremental CSP per requested owner and
keeps other participants fixed. It accepts finite value pools, raw locks,
effective containment, result/state/time limits and a seed. The bounded
scene query evaluates complete candidates together when a field depends on
another scene field. A neutral body choice can be a valid raw completion,
with no effective field contribution. The report distinguishes unresolved
context, cutoff, a finite proof and an effective witness. General prompt
reachability, queries spanning owners, and joint action/complement or
species/trait choices remain outside the modeled search.

## Build and inspect

Run `tools/Build-Scene25.ps1 -SdkRoot <installed SDK> -Validate`. The script
uses the pinned 0.6.0.0 package and stores all outputs in `build/experimental`.
Pass `-MesaDirectory` to stage the pinned RDP renderer. The experimental
Explorer uses its own `runtime25` directory beside the executable.

From the worktree root, the following commands use the same data and schema.

```powershell
./build/experimental/Release/catgirl-scene25.exe build/experimental/scene25 evaluate tests/fixtures/scene25/scene.json
./build/experimental/explorer/CatGirlGraphExplorer.exe --scene-draft tests/fixtures/scene25/scene.json
```

The Explorer opens the existing 3D view with an inspector for the read-only
scene projection. Its rows select the original canonical graph vertices.
New morphology vertices use reserved space within the dense graph.
The newly inserted group receives a stable ID without consuming an
ordinal in the existing groups array, so moved groups retain canonical
IDs and their updated JSON Pointers still identify the authored positions.
The CLI also supports `migrate` (legacy inputs), `rebase` (prior 2.5
drafts), `query` and `edit`. It writes the result to stdout.

The [cross-consumer oracle](../tools/SceneContractOracle/Program.cs) compiles
the pinned Studio Core sources offline and compares both consumers against
the same four catalog files. The [2.5.1 validation report](../evidence/scene25-251.json)
records the graph metrics, immutable IDs and placements, focused test results,
and the native Mesa smoke check.
