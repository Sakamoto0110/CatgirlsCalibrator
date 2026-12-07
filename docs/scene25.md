# Experimental scene contract

The experimental worktree consumes the Studio 2.5.2 catalog. The four
authoritative JSON files are staged byte for byte. The [2.5.1 Studio contract](studio-2.5.1-contract.md)
records the prior revision and its morphology options. The compiler builds
an isolated graph and manifest from the three core files and
[scene25.json](../data/scene25.json). The catalog schema is still
`catgirl.scene-catalog/1`.

## Wire format

[SceneDraft schema](../schemas/scene-draft.schema.json) defines the
`catgirl.scene-draft/1` document. `catalogRef` is `sha256:` followed by
the SHA-256 of UTF-8 lines sorted by file name in ordinal order. Each line is
`name=lowercase-sha256\n`. The four names are `catalog.json`, `outfits.json`,
`prefabs.json` and `scene25.json`.

Evaluation and queries accept the known 2.5 and 2.5.1 references and rebase
them in memory. The CLI's `rebase` command updates `catalogRef` and retains
the wallpaper or mascot intent of older formats as explicit composition.
The original selections, locks, aliases, interaction IDs, responses,
extensions and legacy input remain in the rebased document. Unknown
catalog references remain unresolved. The supplied document and link
overlay are read-only inputs.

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

Compatible one-actor legacy drafts preserve their original composition.
An active action, a non-neutral morphology axis or a composition override
uses the scoped scene model. Clearing those changes restores legacy behavior
when the compatibility flag is still set. The original input is kept under
`legacy.source`.

Contextual application follows Studio Core for scene and participant targets,
composition, coastal and pool options, plain backgrounds, accent use, seated
camera framing and mascot crops. Format determines size independently of
placement. Projected `actorContext.attention` identifies the effective
target and the effects that established it. A locked gaze, eye closure, an
incompatible pose or incompatible attention claims can keep effects dormant.
Studio owns prompt rendering, including how reciprocal conversation is phrased.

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

Run `tools/Build-Scene25.ps1 -SdkRoot <installed Pixie SDK> -Validate`. The script
uses PixieEngine 0.6.0.0 and stores all outputs in `build/experimental`.
Use the workspace CatgirlGraphEngine 0.1.0.2 SDK and build the independent CatgirlCLI first.
The Explorer stages the CLI at its existing Release path.
Pass `-MesaDirectory` to stage the pinned RDP renderer. The experimental
Explorer uses its own `runtime25` directory beside the executable.

From the worktree root, the following commands use the same data and schema.

```powershell
./build/experimental/Release/catgirl-scene25.exe build/experimental/scene25 evaluate tests/fixtures/scene25/scene.json
./build/experimental/explorer/CatGirlGraphExplorer.exe --scene-draft tests/fixtures/scene25/scene.json
```

The Explorer opens the existing 3D view with an inspector for the read-only
scene projection. The same DLL catalog supplies the scene result and the
canonical graph sections used by its selectable rows.
Morphology and composition use separate reserved regions within the dense
graph. The scene model regression checks that all 7,089 cumulative graph
vertices retain their original positions, volumes and radii.
The newly inserted group receives a stable ID without consuming an
ordinal in the existing groups array, so moved groups retain canonical
IDs and their updated JSON Pointers still identify the authored positions.
The CLI also supports `migrate` (legacy inputs), `rebase` (prior 2.5
drafts), `query` and `edit`. It writes the result to stdout.

Run the offline [reference runner](constraint-evaluation.md#verification) to
compile the [scene oracle](../tools/SceneContractOracle/Program.cs) against
the frozen Studio sources. It compares evaluation, migration and actor-local
morphology against the CLI staged in the selected Explorer build. Use
`-SceneCli` when the standalone CLI and Explorer test binaries are in
separate build directories. The [2.5.1 validation report](../evidence/scene25-251.json)
records the earlier graph metrics, immutable IDs and placements, focused test
results, and native Mesa smoke.
