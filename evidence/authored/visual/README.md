# Authored relation screenshots

| Item | Observed |
| --- | --- |
| Implementation commit | 6217abedeb244962783584967db247adb51071d3 |
| Branch | feature/authored-graph-relations |
| Build | CatGirlGraphExplorer.exe, x64 Release, installed public PixieEngine SDK 0.6.0.0 |
| Executable SHA-256 | 015a1edfb9fc1020bd2347c4a06e8c4e2d3262f00842494f745aaaf796bb15b6 |
| Dataset SHA-256 | 13f0b0c37bd6183a8def4ddb967179f5b666312b151806692af48918ff3a6f66 |
| Semantic map SHA-256 | d4ebc87176f5d0603d67bdecc522e24e565271b304826d9429f3564495403f60 |
| Native client framebuffer | 1912 × 829, maximized, 96 DPI / 100% |
| Backend | App-local Mesa 26.2.4 OpenGL in a Windows RDP session |
| GL_RENDERER | llvmpipe (LLVM 23.1.2, 256 bits) |
| GL_VERSION | 4.6 (Core Profile) Mesa 26.2.4 (git-9a0169f2a7) |

The relation with ID 271ea98e-36c0-45a4-9c2c-d68c25e0d519 is test data. Each process used the isolated TEST-FIXTURE-manual-links.json file.

| PNG | Process ID | Action and observed result |
| --- | --- | --- |
| 01_created.png | 25292 | Picked beige from the hair axis and hood as its destination, entered the fixture title, chose Directed, and saved. The inspector shows both canonical IDs and JSON Pointers. The magenta line has an arrow at hood. |
| 02_edited.png | 25292 | Changed the destination to species, the title and annotation, and the direction to Undirected. The stable ID and creation timestamp remain. The updated timestamp and arrow-free line reflect the edit. |
| 03_reopened.png | 7544 | Reopened the app and selected the single authored relation in the library. The edited text, direction, timestamps and both IDs returned from disk. |
| 04_removed_after_reopen.png | 31372 | Reopened the app after confirming removal in the preceding process. The library shows zero authored relations, and the imported count remains 5,722. |
| 05_endpoint_navigation.png | 7544 | Followed From to canonical beige and To to species. The Authored filter exposes the fixture beside the selected species axis. |
| 06_imported_provenance.png | 7544 | Switched back to Both and opened the imported condition for the hood text. The inspector identifies the owning field, its exact source pointer and trait:cat. |

The evidence runner used the visible application and its normal hit targets and input dispatch. Each screenshot comes from the native OpenGL client framebuffer and was encoded as PNG without resizing. Three distinct application processes opened the same test overlay between saves and removal. Camera coordinates match across all six captures. A separate assertion verified that the explicit Focus command moves the camera and Home restores it. The ordinary interactive entrypoint also opened and closed with the isolated empty overlay.

The screenshot results describe presentation and interaction. The associated verification reports include file hashes, current SDK consumption and persisted overlay records.
