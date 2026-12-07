# Weighted selection pilot

Use an Explorer checkout inside the workspace and the Windows x64 Release
workspace preset. The default build uses CatgirlGraphEngine 0.1.0.2, ABI 1,
and stages the matching weighted CLI. The executable validates the actual
app-local DLL against the build's SDK manifest before opening a catalog.
Use a fresh build directory for each SDK selection. For the earlier weighted
candidate, set both `CATGIRL_EXPLORER_ENGINE_SDK_VERSION=0.1.0.1` and
`CATGIRL_GRAPH_ENGINE_SDK_ROOT` to the candidate SDK directory. The installed
0.1.0.1 SDK supports the ordinary Explorer and reports
`weightedSelection: false` in `--identity`.

From the checkout root, using the Visual Studio CMake executable:

```powershell
cmake --preset workspace-package -B build/cge-todo-003
cmake --build build/cge-todo-003 --config Release
$exe = ".\build\cge-todo-003\explorer\CatGirlGraphExplorer.exe"
$pilot = "../../../Evidence/GraphEngine/Calibration/NativePilot/native-pilot.json"
& $exe --identity
& $exe --weighted-replay $pilot build/cge-todo-003/replay.json
& $exe --weighted-pilot $pilot --window-position '-1800,200'
```

The pilot defaults to the staged 2.5.2 scene catalog. Use `--catalog <directory>`
to point at the installed copy or another catalog with the same identity.
Explorer loads the draft and request from `fixture` and displays the native
ranked alternatives. Choose a case to inspect the format and reading pool,
seated-camera conflicts, format locks, or the occupied-hands control. Select
an alternative to see the SDK's reasons, diagnostics, and score contributions.
For an eligible alternative, Explorer applies its returned assignments to a
temporary input and asks the DLL to evaluate the effective fields. **Inspect
effective input** evaluates the original input independently.

Choose a contribution to see its weight, scoped owners and canonical
endpoints. When the pair has a unique matching directed relation in the
catalog, Explorer highlights that relation through the existing anchor and
fold routing. Its type keeps the usual color and arrow. The magnitude adds
bounded brightness, halo and screen-space width. The signed value is shown
in the inspector. A review without a matching relation remains in the
inspector. Either endpoint opens its ordinary vertex inspector, where the
incoming, outgoing and undirected rows are available. Return to the pilot
in **Calibrate** at the same camera position.

The offline replay runs without a window. Its output includes the input
hashes, loaded SDK identity, native rank and sample results, and the control
drafts and requests. In the two-format and reading pools, each mode contains
32,768 ordered draw IDs. The array index is the seed. Separate probes include
a repeated seed and the largest unsigned 64-bit seed. Use a new output file
for each run. CTest validates the recorded counts, conflicts, locks, and
rejection of stale identities. Pass `--cli` to `tests/WeightedReplay.py` to
compare the full Explorer results with the independently staged CLI.

To record the graphical checks in a hidden window, use
`--weighted-smoke <fresh-directory> --weighted-pilot <native-pilot.json>`.
