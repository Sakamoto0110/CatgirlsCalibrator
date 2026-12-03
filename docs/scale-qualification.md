# Scale qualification

The benchmark opens three complete graphs on the approved installed Pixie SDK. The production-sized case reproduces the committed graph byte for byte. The isolated fixtures extend that graph with recursive definitions, directed cycles, dense and sparse branches, hubs, and links between regions. The graph file, overlay, normalization evidence, and revision state stay under `.local/scale`. Use a fresh output directory for each run.

```powershell
py -B tools/scale_catalog.py .local/scale/data/real
py -B tools/scale_catalog.py .local/scale/data/50k --target 50000
py -B tools/scale_catalog.py .local/scale/data/500k --target 500000
.\tools\Build.ps1 -Validate -SoftwareOutputDirectory out/Scale-Release-software
.\tools\Run-Scale.ps1 -Executable out/Scale-Release-software/CatGirlGraphExplorer.exe -Run qualification
```

## Measurement

The normalizer records source reading, hierarchy and index construction, relations and dimensions, round-trip validation, and serialization. The model run opens no graphics context. It measures JSON parsing, graph indexing, classification and revision state, layout construction and validation, linear picking, hierarchy changes, and neighborhood traversal. Neighborhood timings include both the existing interactive emphasis budget and uncapped traversal.

The graphics run draws every marker and edge in the overview. After five warmup frames it measures 100 frames in the native window with VSync disabled. Wall time includes CPU work, driver submission, the completion wait, and buffer swap. Driver submission time can include synchronous drawing on llvmpipe. OpenGL elapsed time brackets the draw and can overlap the measured CPU interval. The two durations cannot be added. A second set of samples enables rasterizer discard with the same view and draw calls solely to estimate the raster-sensitive cost. The difference also captures related scheduling and driver behavior. It is not an isolated hardware raster timer.

Interaction timing includes a pointer click on an actual canonical marker, relation traversal in the viewport, return to the saved view and camera, and three collapse and expand cycles. Explicit focus positions the camera for the picking test. Folding is measured separately from the fully expanded frame samples. The geometry trace splits marker and region construction, hierarchy beam construction, semantic link filtering and construction, and buffer uploads. The process reports resident memory, peak resident memory and private bytes. These are operating system process counters.

The runner starts a fresh process for each case, records the executable hash and runtime renderer, and keeps per-case exit codes and resource limits. The operating system file cache can carry across runs. Compare measurements from the same machine, framebuffer, fixtures, and renderer. The graphics results characterize software rendering on the measured Mesa host.
