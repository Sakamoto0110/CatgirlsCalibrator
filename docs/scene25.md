# Experimental scene contract

This worktree adds the 2.5-A scene model to the cumulative expansion 02 at
`58beb36` in the Explorer and `d540ab7` in the Studio. The three base JSON
files are unchanged. [scene25.json](../data/scene25.json) is the additive
catalog patch. It contains explicit field scopes, reviewed scene options,
vocabulary and one scene preset with local roles. The catalog version is
`catgirl.scene-catalog/1`. The compiler makes a separate graph and manifest.

## Wire format

[SceneDraft schema](../schemas/scene-draft.schema.json) defines the
`catgirl.scene-draft/1` document. `catalogRef` is `sha256:` followed by
the SHA-256 of UTF-8 lines sorted by file name in ordinal order. Each line is
`name=lowercase-sha256\n`. The four names are `catalog.json`, `outfits.json`,
`prefabs.json` and `scene25.json`.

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

Scene-only text uses the reviewed contextual options in the extension. A
choice with no reviewed variant is inapplicable in the new scene context.
Explicit targets can be scene, active character or active interaction IDs.
The compatible legacy input, with its chosen outfit, original color and
unknown metadata, survives under `legacy.source`. Use the legacy Studio
composition path until explicit promotion. The new background tint uses the
scene accent, separate from the actor accent.

The CLI query uses the existing incremental CSP per requested owner and
keeps other participants fixed. It accepts optional finite value pools, raw
locks, effective containment, result/state/time limits and a seed.
Joint searches across dependent contextual fields, custom values, automatic
fallbacks and general prompt reachability are outside this solver projection.
The report distinguishes unresolved context, cutoff, a finite proof and an
effective witness. It does not materialize combinations of actors.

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
The new vocabulary is positioned in a reserved margin and leaves all
cumulative 2.0 placements unchanged. The CLI also supports `migrate`,
`query` and `edit`. It reads draft and request JSON files and prints the
result for a caller to save separately.

The [cross-consumer oracle](../tools/SceneContractOracle/Program.cs) compiles a
read-only copy of 2.5-B Core and checks the shared fixture and legacy adapter.
The focused regression results and the catalog digests are recorded in
[the evidence report](../evidence/scene25.json).
