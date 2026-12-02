# Cat Girl Graph Explorer

Cat Girl Graph Explorer is a Windows C++ application for inspecting the Catgirl Studio catalogs as a heterogeneous graph in 3D. It starts with the neutral catalog state. It has its own executable, window, render loop and Git repository.

## Build and run

Use PowerShell 7, Python 3 for regeneration and validation, and the Visual Studio 2026 C++ toolchain selected by the Windows x64 Pixie SDK. The workspace is pinned to the local VAW Pixie baseline generation 4 with the public PixieEngine SDK 0.6.0.0. The GPU must supply OpenGL 4.5. The app reads the Windows Segoe UI font installed on the host.

From the project root, run the following.

```powershell
pwsh -File .\tools\Build.ps1
.\build\build\explorer\CatGirlGraphExplorer.exe
```

The build script resolves the active VAW baseline and configures the independently registered SDK consumer. Pass -VawLauncher if the canonical launcher is installed somewhere other than the sibling VAW workspace. The executable folder contains its staged runtime and normalized dataset. Keep that folder together when moving the app locally.

## Windows RDP

The local RDP release uses Mesa 26.2.4 llvmpipe. When the pinned Mesa files are available in .local/mesa, the build also stages a software-rendered release at out/Release-software. To prepare this release on another checkout, pass -MesaDirectory with the folder containing the x64 DLLs from the pinned Mesa distribution. The build checks both hashes from config/mesa-rdp.json before staging. The SDK and its staged Pixie runtime retain their verified identities.

Open out/Release-software/CatGirlGraphExplorer.exe on the current RDP machine. From Windows with a working OpenGL driver, use the executable from build/build/explorer. The staged RDP edition selects llvmpipe at startup.

## Controls

| Control | Action |
| --- | --- |
| Left click in the viewport | Select the frontmost vertex under the cursor |
| Right drag | Rotate around the camera target |
| Middle drag | Pan the view |
| Mouse wheel in the viewport | Zoom |
| W and S | Zoom in and out, including short taps |
| A, D, Q and E | Move the camera sideways or vertically |
| Shift+W and Shift+S | Move the camera forward and backward |
| F | Focus the selected vertex or its volume |
| Home | Restore the overview camera |
| 1, 2, 3 | Select Catalog, Outfits or Prefabs |
| Up and Down | Select the parent or first child |
| Left and Right | Select a sibling |
| Mouse wheel over the inspector or Page Up and Page Down | Scroll the inspector |
| Click an inspector row with a link | Select the referenced vertex |
| Esc | Clear the selection |

## Data and validation

The three source documents are held under data/source with their verified byte lengths and hashes. Run the normalizer after replacing them with a compatible catalog revision.

```powershell
py -B .\tools\normalize.py
pwsh -File .\tools\Build.ps1 -Validate
```

Validation passes through the governed SDK identity probe, deterministic normalization, the graph and layout tests, and a graphics run with reproducible input and timed rendering. The graphics run writes its report and two framebuffer captures into build/validation. The committed evidence records the initial dataset, input and runtime identities, test outcomes and local graphics measurements.

See [the dataset contract](docs/data-contract.md) for graph identity and future Batch Sequencer and Batch History integration. See [the PixieEngine limits](docs/pixieengine-limitations.md) for the public SDK integration.

The vendored [JSON for Modern C++ header](https://github.com/nlohmann/json/releases/tag/v3.12.0) is pinned to 3.12.0 and includes its MIT notice in third_party/nlohmann.
