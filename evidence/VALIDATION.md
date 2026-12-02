# Validation

## Dataset and layout

| Measure | Result |
| --- | ---: |
| Vertices | 4,429 |
| Hierarchy edges | 4,428 |
| Declared reference edges | 1,269 |
| Total edges | 5,697 |
| Declared dimensions | 70 |
| Sum of enumerated axis cardinalities | 825 |
| Largest enumerated axis cardinality | 44 |
| Maximum hierarchy depth from the synthetic root | 9 |

Regeneration matches the staged graph byte for byte. The graph round-trips all three source documents with unique vertex IDs, one parent for each non-root vertex and zero unresolved declared references. Source and normalized checksums are recorded in [source evidence](sources.json) and [dataset validation](dataset-validation.json).

The C++ model test checks deterministic coordinates, positive volumes, containment, separation of siblings and radius scaling through 128 hierarchy levels. A weighted cross-domain edge is exercised only in memory. Layout is identical before and after adding it and traversing the hierarchy.

## Runtime and controls

VAW configure-consumer and test-consumer passed against generation 4 before feature implementation. [Baseline evidence](baseline-consumption.json) records the headers, actual loaded DLL and governed receipt identities. The standalone executable also checks its loaded Pixie SDK and build IDs against its compiled inputs.

The desktop window was opened directly from the Mesa release on Windows RDP. Overview, wheel zoom-out, W and S zoom, and click selection were checked in the actual window. The graphics smoke test replays rotation, wheel zoom, quick W and S zoom taps, middle-button pan, flight, picking, hierarchy traversal, focus, inspector scrolling and link activation through the application's input and interaction paths. It saves a frame for [overview](overview.png) and [inspection](inspector.png).

The graphics measurement uses Mesa 26.2.4 llvmpipe in the RDP session. It renders the full graph and rotates the camera on each timed frame. After warm-up, it records CPU wall time through completion of the OpenGL commands and present with vertical sync disabled. The exact framebuffer size, frame counts, timing results, renderer and loaded module are in [runtime validation](runtime-validation.json). This measurement covers the software OpenGL configuration used for local delivery.
