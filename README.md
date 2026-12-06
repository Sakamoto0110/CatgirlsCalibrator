# Cat Girl Graph Explorer

Cat Girl Graph Explorer is a Windows C++ application for inspecting the Catgirl Studio catalogs as a heterogeneous graph in 3D. It starts with the neutral catalog state. It has its own executable, window, render loop and Git repository.

## Build and run

Use PowerShell 7, Python 3 for regeneration and validation, and the Visual Studio 2026 C++ toolchain selected by the Windows x64 Pixie SDK. The workspace is pinned to the local VAW Pixie baseline generation 4 with the public PixieEngine SDK 0.6.0.0. The GPU must supply OpenGL 4.5. The app reads the Windows Segoe UI font installed on the host.

The Explorer uses the installed CatgirlGraphEngine 0.1.0.1 SDK for the canonical graph, constraints, configuration search, scene evaluation, and authored overlay diagnostics. It projects the DLL's graph sections into local geometry and navigation indices. The build uses the workspace SDK by default. Set `CATGIRL_GRAPH_ENGINE_SDK_ROOT` in CMake to use an SDK installed elsewhere. `CatGirlGraphExplorer.exe --identity` reports the version, path, and SHA-256 of the loaded DLL.

Build and install the independent CatgirlCLI under `CatgirlCLI/build/consolidated` before building all Explorer targets. The Explorer stages that executable at the existing `Release/catgirl-scene25.exe` path in its build directory. Set `CATGIRL_SCENE_CLI` in CMake to stage a build from another location.

From the project root, run the following.

```powershell
pwsh -File .\tools\Build.ps1
.\build\build\explorer\CatGirlGraphExplorer.exe
```

The build script resolves the active VAW baseline and configures the independently registered SDK consumer. Pass -VawLauncher if the canonical launcher is installed somewhere other than the sibling VAW workspace. The executable folder contains its staged runtime, normalized dataset, and semantic map. Keep that folder together when moving the app locally.

## Windows RDP

The local RDP release uses Mesa 26.2.4 llvmpipe. When the pinned Mesa files are available in .local/mesa, the build also stages a software-rendered release at out/Release-software. To prepare this release on another checkout, pass -MesaDirectory with the folder containing the x64 DLLs from the pinned Mesa distribution. The build checks both hashes from config/mesa-rdp.json before staging. The SDK and its staged Pixie runtime retain their verified identities.

Open out/Release-software/CatGirlGraphExplorer.exe on the current RDP machine. From Windows with a working OpenGL driver, use the executable from build/build/explorer. The staged RDP edition selects llvmpipe at startup.

## Controls

| Control | Action |
| --- | --- |
| Click a vertex in the 3D scene | Select the visible graph vertex |
| Click a macro, axis, or linked row in the inspector | Navigate to that semantic location |
| Right drag | Look around from the current camera position |
| Alt + right drag | Orbit the current target at the same distance |
| Middle drag | Pan the view |
| Mouse wheel in the viewport | Zoom |
| Ctrl + mouse wheel over the graph | Narrow or widen the vertical field of view from 25° to 90° |
| Ctrl+0 | Restore the vertical field of view to 52° |
| W or E / S or Q | Move up / down along the camera's local vertical axis |
| A and D | Move the camera left and right |
| Shift+W and Shift+S | Move the camera forward and backward |
| F | Focus the selected vertex or its volume |
| F1 | Toggle all 3D volume outlines for the current session. Outlines start visible. |
| Home | Restore the overview camera and the 52° field of view |
| 1 through 8 | Open one of the first eight macrodomains in the inspector |
| Arrow keys | Select the parent, first child, or a sibling |
| Collapse / Expand branch or X | Change the selected vertex's descendant visibility in the viewport |
| Follow link or T | Reveal and focus the other endpoint of the inspected relation |
| Back or Backspace | Return to the previous selection and camera, restoring folds opened by that navigation |
| Mouse wheel over the inspector or Page Up and Page Down | Scroll the inspector |
| Click an inspector row with a link | Select the referenced vertex |
| Esc or Overview | Return to the semantic overview with the camera stationary |

The field of view applies to the current session. Ctrl + wheel up narrows the view, and Ctrl + wheel down widens it. Adjusting the field of view or pressing Ctrl+0 keeps the camera and its target in place. Focus, window resizing and inspector Back preserve the current field of view.

Right drag turns the camera in place at a fixed angular sensitivity. Alt switches the same drag to orbit around the current target. Press or release Alt during the drag to change modes without moving the camera until you move the pointer. Shift+W and Shift+S translate the camera along its current view direction while retaining its orientation and zoom distance.

The scene shows the current dataset's vertices, structural volumes and connections by source.
The inspector exposes semantic subdomains, axes, options, declared relations, and the original source hierarchy.
A shared option links to its canonical graph ID. Select a relation to see both endpoints and its provenance.
Use Source tree to browse the original JSON document structure.

The scene starts fully expanded. A folded branch keeps its canonical root and routes crossing links
through that root. Select the root to inspect relations on its folded descendants and reach their real
endpoints. The inspector's From and To controls reveal an endpoint with the camera stationary.
Viewport Follow also focuses it. Fold and reveal affect only hierarchical containment. Back preserves
changes made explicitly to other folds and leaves authored data untouched.

## Authored relations

Select a vertex, open **New link from selected vertex**, and browse to a second vertex to capture it as the destination. The inspector supports direction, title, annotation, editing, endpoint navigation and removal. **Links** opens the authored library and the provenance filters distinguish imported and authored rows. See [authored relations](docs/manual-links.md) for the persistent file format and recovery behavior.

## Extensible catalogs and typed relations

The catalog launcher accepts an external dataset, classification and revision ledger. The inspector supports typed authored relations, intensity, conflict and unresolved diagnostics, and a filtered neighborhood. See [catalog evolution](docs/catalog-evolution.md) and the [relation schema](schemas/semantic-relations.schema.json).

Use **Filters** to distinguish explicit, derived and authored relations and set the semantic neighborhood depth. Select a relation to inspect its evidence and press **T** to follow it in 3D. See the [semantic connectivity rules](docs/data-contract.md#semantic-connectivity).

## Configuration search

Open **Rules** to set draft choices, then **Explore configurations** to find, enumerate, sample or count completions in selected scopes. See [configuration search](docs/configuration-search.md) for the scope rules and the meaning of each result.

## Data and validation

The three source documents are held under data/source with their verified byte lengths and hashes. Run the normalizer after replacing them with a compatible catalog revision.

```powershell
py -B .\tools\normalize.py
pwsh -File .\tools\Build.ps1 -Validate
```

Validation passes through the governed SDK identity probe, deterministic normalization, the graph and layout tests, and a graphics run that checks viewport picking and semantic navigation. The graphics smoke test writes its report into build/validation.

The opening view packs the source hierarchy into rounded 3D clusters. Use `--layout reference` for the historical layout, box outlines and camera. Use `--capture-overview <file.ppm>` to capture the opening view at the normal window size, with optional `--catalog <directory>` and `--layout reference`. The original `--capture-spatial <file.ppm>` captures the historical layout and viewport aspect.

In the connected layout, relations between sources share curved corridors through the active cluster poles at every distance. Approaching the sources reveals more strands along those paths. Neighborhood relations between sources use the same poles. The single inspected relation draws straight between its visible vertices. Use `--anchor-smoke <directory>` to capture the detail transition, verify the rendered pole crossings and exercise filters and cluster edits. [Cluster anchors and edge routing](docs/cluster-anchors.md)

The connected layout keeps spheres separate in 3D. Use `--capture-overview <file.ppm> --focus <vertex-id>` for a focused capture or add `--volumes off` to hide the outlines in the captured frame.

Drag a top-level cluster name with the left mouse button to move its whole branch in the camera plane. Hold Shift and drag vertically to change depth. Drag upward to move the cluster away from the camera. Alt+wheel over the name spreads or contracts the nodes while keeping their marker radii fixed. The names remain interactive when F1 hides outlines. A click selects the cluster without moving it. Use Home to fit the edited map and bring distant names back into view.

The connected layout saves absolute centers and spacing by cluster ID to `runtime25/cluster-layout.json` beside the executable. Use `--cluster-layout <file.json>` to keep a separate placement file. Select a cluster to reset it to automatic in the inspector. The overview inspector can reset all clusters in the current catalog together. Clusters absent from the catalog keep their saved placement. Home resets only the camera. The historical `--layout reference` uses the original positions and disables cluster editing.

Cluster envelopes stop at other clusters and at the root marker. A single reset waits for the automatic position to be clear. A spacing edit stops at the calculated marker clearance floor or the available envelope space. When revised catalog geometry requires more space, the Explorer raises saved spacing to the required floor and can move a saved center clear of its neighbors. Edits stay in the session if the placement file cannot be loaded or saved.

Use `--capture-semantic <directory>` to record the application-driven navigation walkthrough, including the hoodie-to-hood relation, the focused Capuz property and its maximum zoom. The walkthrough writes PPM screenshots and a JSON record of the canonical vertex, relation and camera state for each step.

See [the dataset contract](docs/data-contract.md) for graph identity and future Batch Sequencer and Batch History integration. See [the PixieEngine limits](docs/pixieengine-limitations.md) for the public SDK integration.

The vendored [JSON for Modern C++ header](https://github.com/nlohmann/json/releases/tag/v3.12.0) is pinned to 3.12.0 and includes its MIT notice in third_party/nlohmann.
