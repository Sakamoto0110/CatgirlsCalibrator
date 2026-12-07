# Node markers and selection

Hexagonal prisms identify groups and other branches. Octahedra identify
properties with children. Spheres identify terminal values and metadata.
The normal cluster palette still supplies each marker's base tint. Branches
have softly shaded faces and a depth-tested inner silhouette. The prism's
outline is wider and brighter than the octahedron's.

A selected marker has a gold silhouette and amber face within its visible
surface. Only the selected marker gets the gold treatment. Its direct
children, incident catalog and resolved manual endpoints, and ancestors
retain full brightness. Remaining markers use 45 percent of their
rendered RGB. Opening a relation or folding a branch uses the same
canonical vertex roles as the node inspector. Clearing the node restores
the resting palette. The interaction keeps the existing world-space
picking radius and fold visibility. At very close range this hit volume
can extend slightly beyond a rendered prism or octahedron.

The renderer exposes the current canonical roles through
`Renderer::NodeContext()`. A vertex can have more than one contextual role.
The marker pass refreshes its selection data when the selection or manual
revision changes. The normal 0.1.0.2 build and the candidate 0.1.0.3 build
use the same marker code.

## Reproduce the product views

Run these commands from an Explorer checkout inside the workspace with the
existing Release build. The fixture contains the study cameras and the
Outfits contrast check. The app opens a hidden 1440 × 900 window, captures
the regular graph and inspector, and writes the selection, depth, and GPU
results beside the frames. Choose a fresh output directory each time.

```powershell
$build = 'build/cge-node-selection'
$app = Join-Path $build 'explorer/CatGirlGraphExplorer.exe'
& $app --identity
& $app --node-selection-smoke 'build/node-selection-replay' `
  --catalog (Join-Path $build 'explorer/data/scene25') `
  --views 'tests/fixtures/node-selection-views.json'
```

## Build with the connection-review candidate

Configure a separate Release build with the exact 0.1.0.3 package and its
app-local compatibility CLI. The weighted CLI for the default 0.1.0.2 build
uses a different DLL. `--identity` reports the version, SDK ID, and hash of
the loaded module.

```powershell
$sdk = (Resolve-Path '../../../CatgirlGraphEngine/build/cge-todo-0035/sdk-candidate').Path
$cli = (Resolve-Path 'build/cge-todo-0035/compatibility-cli/bin/Release/catgirl-scene25.exe').Path
cmake --preset workspace-package -B build/cge-node-selection-0035 `
  '-DCATGIRL_EXPLORER_ENGINE_SDK_VERSION=0.1.0.3' `
  "-DCATGIRL_GRAPH_ENGINE_SDK_ROOT=$sdk" "-DCATGIRL_SCENE_CLI=$cli"
cmake --build build/cge-node-selection-0035 --config Release
& ./build/cge-node-selection-0035/explorer/CatGirlGraphExplorer.exe --identity
& ./build/cge-node-selection-0035/Release/catgirl-scene25.exe --identity
```
