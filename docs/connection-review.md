# Connection review

Connection review is an opt-in Explorer workflow for a current scene draft
and a separate preferences file. It requires the CatgirlGraphEngine
calibrated-connections operation. The normal 0.1.0.2 SDK build continues to
support the ordinary Explorer and the read-only weighted pilot. Check
`calibratedConnections` and the loaded module identity with `--identity`.

Use an Explorer checkout inside the workspace. For the isolated SDK 0.1.0.3,
select that exact version, the candidate package directory, and a
compatibility CLI built against the same package.

```powershell
cmake --preset workspace-package -B build/cge-todo-0035 `
  '-DCATGIRL_EXPLORER_ENGINE_SDK_VERSION=0.1.0.3' `
  '-DCATGIRL_GRAPH_ENGINE_SDK_ROOT=<candidate SDK directory>' `
  '-DCATGIRL_SCENE_CLI=<isolated 0.1.0.3 CLI executable>'
cmake --build build/cge-todo-0035 --config Release
$app = '.\build\cge-todo-0035\explorer\CatGirlGraphExplorer.exe'
$pilot = '../../../Evidence/GraphEngine/Calibration/NativePilot/native-pilot.json'
& $app --connections-draft $pilot --connection-preferences build/cge-todo-0035/review.json `
  --window-position '-1800,200'
```

You can supply either a scene draft or the native pilot report, which
provides its recorded draft. Explorer uses the staged scene catalog unless
you pass `--catalog`. Use a distinct path for the preferences file.

## Browse and review

1. Select a canonical graph choice and open **Calibrate**. The source remains
   fixed while you search and change tabs. To replace it, select another
   vertex and choose **Use selected node as source**. The mirror selfie's
   four outgoing defaults are available in **Inspect** and under **Existing
   connections**.
2. Open a destination category to request its first page. Click the keyword
   field or use Ctrl+F, then press Enter to search labels and canonical IDs.
   The scope button switches between destination and catalog search.
   **Tools** exposes the relation type, direction, scope, and context actor.
   The relation type filter accepts an exact type such as `preference`.
3. Choose a destination. Explorer displays the SDK's eligibility, origin,
   direction, scope, canonical endpoints, and any reasons. Only a new
   eligible directed `preference` can be authored. Enter its initial
   weight and choose **Preview preference**. The graph shows one labeled
   temporary path and the inspector shows the native score before and after.
4. **Cancel** discards the preview. Switching tabs retains the pending review,
   and **Back** asks you to finish or cancel it before closing its results.
   **Save preference** revalidates the preview and writes the complete returned
   preference revision. Use **Reload saved preferences** to load a newer
   revision or confirm a saved result. Choose a saved preference and confirm
   **Remove preference** to restore the original catalog relation or previous
   absence. Existing weights are read-only.

The Explorer reads categories for one origin and requests a bounded page
when a category or search is opened. It renders only the chosen preview or
override. The preferences file is independent of the catalog and manual
links. A save compares the file under an exclusive sibling lock before
applying the SDK's serialized revision by atomic replacement. Stale or
unreadable documents retain their bytes and show a reason in the inspector.

The graphical smoke uses a fresh output directory and a hidden window.
It supplies a disposable preference weight for the landscape test.

```powershell
& $app --connections-smoke build/cge-todo-0035/connections-smoke --connections-draft $pilot
```

## Edit a saved weight

The 0.1.0.4 candidate opens Calibrate on the selected source's existing
connections. Reviewed preferences and catalog relations appear in separate
groups. Open **Tools** to inspect structural fields, change filters, or reload.
Use **Add connection** to search for a destination. **Browse categories**
opens the category list on demand. Ctrl+F focuses the active search scope.

Choose an eligible destination and select **Set weight**, or open a saved
preference and select **Edit weight**. Drag the slider from -1 to +1 in steps
of 0.01, with a mark at zero, or enter a finite number in the same range.
Both controls use the same proposed weight. A blank or invalid field blocks
preview. Changing the value clears the previous preview.

Choose **Preview** to see the Engine's previous and proposed scores, their
difference, affinity, penalty, and contribution counts. **Show details**
exposes canonical endpoints and the contribution terms. **Cancel** discards
the preview. **Save** validates the exact proposal again and atomically
replaces the saved revision. If a different editor wins, choose **Reload
saved preferences** before retrying. A confirmed **Remove preference**
returns the pair to unreviewed. A saved zero stays reviewed.

To build and replay the 0.1.0.4 product in isolation, run from an Explorer
checkout inside the workspace. The smoke opens a hidden Release window and exercises the
actual controls with a disposable store.

```powershell
$sdk = (Resolve-Path '../../../CatgirlGraphEngine/build/cge-todo-004/sdk-candidate').Path
$cli = (Resolve-Path '../../../CatgirlCLI/build/cge-todo-004/bin/catgirl-scene25.exe').Path
cmake --preset workspace-package -B build/cge-todo-004 `
  '-DCATGIRL_EXPLORER_ENGINE_SDK_VERSION=0.1.0.4' `
  "-DCATGIRL_GRAPH_ENGINE_SDK_ROOT=$sdk" "-DCATGIRL_SCENE_CLI=$cli"
cmake --build build/cge-todo-004 --config Release
$app = './build/cge-todo-004/explorer/CatGirlGraphExplorer.exe'
$fixture = '../../../CatgirlGraphEngine/tests/fixtures/calibrated-connection-weight-edit.json'
& $app --identity
& $app --connection-edit-smoke build/cge-todo-004/edit-replay --connections-draft $fixture
```

