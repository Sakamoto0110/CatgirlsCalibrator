# Incremental scene geometry

The Explorer keeps the expanded marker, outline, hierarchy and semantic geometry in persistent Pixie mesh batches. Source trees are stored in depth-first order for the scene cache. Hierarchy batches follow that order. Semantic batches group by their existing material and endpoint regions, with bounded batch sizes. The spatial layout and canonical vertices are shared by picking, rendering and the inspector.

An explicit fold updates visibility inside its subtree. The visibility delta identifies the vertices whose visible ancestor changed. Imported adjacency and the resolved authored adjacency identify affected link batches. Entirely hidden batches are omitted from drawing while their original buffers stay resident. A mixed batch keeps a replacement for its current routes. Expanding back to the original routes reuses its original buffer. Identical replacement routes also keep their buffer. The folded outline is independent of the stored marker and links.

An edge joining two vertices hidden by the same ancestor has no visible beam. A crossing edge attaches to the visible ancestor on the folded side. The inspector and Follow action still resolve the original edge and its canonical endpoints. Selection and highlighting use separate buffers. If several hierarchy operations arrive before the next frame, the cache rechecks visibility against the current hierarchy and reuses the buffers with matching draw routes.

## SDK capabilities

PixieEngine 0.6 exposes creation and replacement of complete mesh buffers through its 3D renderer. The lower-level buffer and vertex array can supply OpenGL names and instance-rate attributes. The public 3D draw interface uses complete meshes and has no subrange or per-instance draw entry point. Bounded batches allow localized uploads with the existing geometry, materials and shader.

## Qualification

Use the same local fixtures and approved Mesa package from [scale qualification](scale-qualification.md).

```powershell
.\tools\Build.ps1 -Validate -SoftwareOutputDirectory out/Incremental-Release-software
.\tools\Run-Scale.ps1 -Executable out/Incremental-Release-software/CatGirlGraphExplorer.exe -Run incremental -Modes graphics
```

The graphics benchmark records geometry built and uploaded, scene preparation, collapse and expand through presentation, fully expanded frame times, cache payload and process memory. The additional round trip tests nested folds, follows a relation to a folded endpoint, restores the folds and then selects the same canonical marker after reopening. See the [measured comparison](../evidence/incremental-geometry.json) for the reference and incremental runs.
