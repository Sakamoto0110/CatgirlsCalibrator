# Partial constraint evaluation

Open **Rules** in the Explorer inspector. Select an axis or a slot-scoped property, then add or remove canonical options. The inspector reports local conflicts and lets you open each declaration in the source tree. The 3D scene rings the options in the active scope and the affected unscoped values. The existing marker positions, selection, focus and folding controls remain available.

A scope consists of a canonical axis ID and, for an outfit property, a canonical slot ID. Two fields can share the same option vertex and hold independent selections. Adding another value to a single-choice scope preserves both explicit values and reports the conflict. A selection in a hidden slot remains in the draft. The rules layer is session-local.

**Available** means the option passes the rules established in its scope. **Blocked** means an applicable rule excludes it. **Inapplicable** means the slot or property is absent in the established context. **Unknown** means more information is needed to determine the applicable rule. The evaluator reports a local fixed point. [Implicit configuration search](configuration-search.md) uses this evaluator to check completions in a separately scoped model.

## Consumer rules

The CatgirlGraphEngine DLL evaluates the catalog declarations through the canonical source tree. The Explorer keeps the session controls and maps returned domains and explanations to visual vertices. The comparison runs Catgirls Studio's local C# `OutfitEngine` and `PromptEngine` against the three Explorer source files. This includes the expanded catalog and prefabs and uses the same outfit definitions.

| Rule family | Draft behavior |
| --- | --- |
| Outfit mode and coverage | Mode membership gates slots. Coverage uses all pieces in a mode, including covered pieces. The first piece in mode order that covers the main slot supplies the legs flag. A missing input is evaluated conservatively across candidate options. |
| Theme | A themed piece is offered under its named theme. An explicit piece in an established active slot can narrow the theme domain. This inferred restriction carries the piece declaration and leaves the explicit theme selection intact. |
| Outfit properties | A slot rule is inherited. A piece entry replaces that rule object, and null removes the property. The effective `fixed` takes precedence over `allow`. A property value belongs to the slot where the user selected it. |
| Defaults and catalog references | Defaults remain optional. An effective `@variable` property default can point to an explicitly selected canonical value. A default hint remains separate from the required domain. |
| Multiple-choice picker | Options in the same authored exclusion slot conflict in the desktop picker. The concrete picker replaces the earlier chip. The draft retains both values and reports the conflict. The lower-level import function accepts distinct IDs in a list, so that import behavior is separate. |
| Relationships | Hierarchy and provider references remain structural. Co-occurrences and authored links remain associations. Lexical template guards retain their source locations and have no selection implications here. |

Unspecified values are left open even when Catgirls Studio would fill a concrete outfit from defaults. Automatic fallback substitution, including the under-top fallback, the legacy `@theme` alias, custom free text and hex colors, dynamic prompt reachability, and prefab application with locks are outside the draft rules. A property affected by the known under-top fallback remains unknown. Fixed precedence and reciprocal coverage were checked against the consumer using in-memory variants. The real catalog has no fixed-property case.

Independent edits update their own domains. An edit to a mode, piece or theme rebuilds the connected wardrobe component from the explicit selections. Its forward passes only narrow the theme domain while visibility guards can be decided. Removing a value starts that component from the remaining explicit choices and restores options whose exclusions no longer apply. A property edit updates its slot-scoped domain. A catalog edit can also refresh an optional default that explicitly references it. No selection combinations are materialized.

## Verification

`tools/Build.ps1 -Validate` runs the C++ constraint, graph layout, and authored overlay tests, followed by the native graphics replay. The graphics replay exercises selection, conflict reporting, removal and restoration with a stable camera.

The reference runner verifies the SHA-256 of the frozen Studio source archive
and compiles both C# oracles against that snapshot with an empty local NuGet
source. The snapshot includes the captured Studio sources at base
`03efc50f9bf8c3fcff25792d973a350a910c9126`. The runner generates Explorer search
evidence from the selected build and compares its witnesses and exhaustive
counts to the frozen implementation.

```powershell
pwsh -File ./tools/Run-ReferenceOracles.ps1 -ExplorerBuild ./build/experimental
```

Use `-ReferenceArchive` to point to a relocated copy of
`Evidence/GraphEngine/Consolidation/Baseline/sources/studio.zip`. The runner
writes the build outputs and reports to a fresh directory under
`.local/reference-oracles`. Use `-OutputDirectory` to give that run a fixed path.
