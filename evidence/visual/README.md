# Semantic navigation evidence

| Item | Observed |
| --- | --- |
| Source commit | 9616b24906c1d8c312f2ceb62a3fd967b7118a7d |
| Implementation branch | feature/semantic-graph-navigation |
| Executable | CatGirlGraphExplorer.exe, x64 Release with the installed public PixieEngine SDK 0.6.0.0 |
| Executable SHA-256 | 22c3819861c3a99f15d16adb05130120b366eb5cd793c6a82ba0335c2d432da6 |
| Loaded dataset SHA-256 | 13f0b0c37bd6183a8def4ddb967179f5b666312b151806692af48918ff3a6f66 |
| Loaded map SHA-256 | d4ebc87176f5d0603d67bdecc522e24e565271b304826d9429f3564495403f60 |
| Framebuffer | 1912 × 829, maximized window, 96 DPI / 100% |
| Backend | App-local Mesa 26.2.4 OpenGL in a Windows RDP session |
| GL_RENDERER | llvmpipe (LLVM 23.1.2, 256 bits) |
| GL_VERSION | 4.6 (Core Profile) Mesa 26.2.4 (git-9a0169f2a7) |

## Required captures

| File | Action | Selected graph ID | Observed |
| --- | --- | --- | --- |
| 01_overview.png | Open the overview | None | All eight named regions and the relation legend are visible. |
| 02_hair_expanded.png | Open Cabelo, expand Color, and select hairDyeColor | catalog#/k:vars/k:hairDyeColor | The anchor is highlighted. The inspector shows its JSON pointer, its 29 options, and the link to the canonical colors domain. |
| 03_outfit_cat_condition.png | Open the hood axis, choose Up, select en, and click its condition relation | outfits#/k:props/k:hood/k:options/id:up/k:en | The amber beam ends at species. The inspector identifies template-condition, trait:cat, and outfits.json#/props/hood/options/1/en. |
| 04_prefab_cat_condition.png | Open Pose e atuação and Pose presets, choose ombro, select pose, and click its condition relation | prefabs#/k:prefabs/id:ombro/k:pose | The amber beam ends at species. The inspector shows trait:cat and traces the declaration to prefabs.json#/prefabs/3/pose. |

## Numbered navigation sequence

Read the sequence in order, starting at 01_overview.png. Insert 02_hair_expanded.png between 05_01 and 05_02, 03_outfit_cat_condition.png before 05_04, and 04_prefab_cat_condition.png before 05_06.

| File | Action | Selected graph ID | Observed |
| --- | --- | --- | --- |
| 05_01_hair_subdomain.png | Expand Cabelo and open Color | None | The selected subdomain reveals its three axes. |
| 05_02_hair_option.png | Select Beige from the hair axis | catalog#/k:lists/k:colors/id:beige | The source pointer belongs to the shared catalog list. The camera stays at the overview pose. |
| 05_03_shared_colors.png | Go back to the hair axis and follow colors | catalog#/k:lists/k:colors | The inspector opens the shared domain under Vocabulários reutilizáveis at its canonical ID. |
| 05_04_relation_destination.png | Click To in the outfit condition inspector | catalog#/k:vars/k:species | The destination opens in Identidade e corpo, with the camera at the same pose. |
| 05_05_relation_return.png | Click Back from species | outfits#/k:props/k:hood/k:options/id:up/k:en | The source scalar and its selected relation return. |
| 05_06_explicit_focus.png | Click Focus on the prefab condition | prefabs#/k:prefabs/id:ombro/k:pose | The camera reframes the source. The target can move outside the viewport at this magnification, and its inspector link stays visible. |
| 05_07_overview_reset.png | Press Home | None | The overview camera and all eight regions return. |

## Capture and limits

The visible, maximized application drew each state in its native OpenGL framebuffer. Its validation runner activated the hit targets through the normal input path. The captured framebuffer pixels were encoded losslessly as PNG at their original dimensions. The captures cover the full application client area.

The session was disconnected according to Windows session status. Windows Graphics Capture returned 0x80070057 when attempting to acquire the monitor. The numbered PNGs provide the complementary navigation evidence for this session.

[runtime-validation.json](runtime-validation.json) records the observed backend, native runtime identities, state IDs, relation records and camera positions. The position is identical through selections and relationship jumps. Only the explicit Focus step changes it, and Home restores it. The structural checks and the export manifest establish graph counts and integrity.
