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
revision changes. Every SDK selection uses the same marker code.

## Reproduce the product views

Run these commands from an Explorer checkout inside the workspace with the
existing Release build. The fixture contains the study cameras and the
Outfits contrast check. The app opens a hidden 1440 × 900 window, captures
the regular graph and inspector, and writes the selection, depth, and GPU
results beside the frames. Choose a fresh output directory each time.

```powershell
$build = 'build/cge-node-selection'
$app = Join-Path $build 'explorer/CatgirlsCalibrator.exe'
& $app --identity
& $app --node-selection-smoke 'build/node-selection-replay' `
  --catalog (Join-Path $build 'explorer/data/scene25') `
  --views 'tests/fixtures/node-selection-views.json'
```

## Build with connection review

The default 0.2.0.0 build already includes connection review. `--identity`
reports the version, SDK ID, and hash of the loaded module, for both the
app and its staged CLI.

```powershell
cmake --preset workspace-package -B build/cge-node-selection
cmake --build build/cge-node-selection --config Release
& ./build/cge-node-selection/explorer/CatgirlsCalibrator.exe --identity
& ./build/cge-node-selection/Release/catgirl-scene25.exe --identity
```
