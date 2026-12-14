# Connection review

Connection review is an opt-in Explorer workflow for a current scene draft
and a separate preferences file. It requires the CatgirlEngine
calibrated-connections operation, available since 0.1.0.3. The default 0.2.0.0
SDK build includes it, the weight edit added in 0.1.0.4 and the read-only
weighted pilot. Check `calibratedConnections` and the loaded module identity
with `--identity`. The pre-rename candidates 0.1.0.3 and 0.1.0.4 were
published as CatgirlGraphEngine; build them with the Calibrator before the
rename (commit `2c0c05a`).

Run from the Calibrator checkout inside the workspace, using the default build.

```powershell
cmake --preset workspace-package -B build/connections
cmake --build build/connections --config Release
$app = '.\build\connections\explorer\CatgirlsCalibrator.exe'
$pilot = '../Evidence/GraphEngine/Calibration/NativePilot/native-pilot.json'
& $app --connections-draft $pilot --connection-preferences build/connections/review.json `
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

Since 0.1.0.4 the Engine opens Calibrate on the selected source's existing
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

To replay the weight edit with the default build, run from the Calibrator
checkout. The smoke opens a hidden Release window and exercises the
actual controls with a disposable store.

```powershell
$app = './build/connections/explorer/CatgirlsCalibrator.exe'
$fixture = '../CatgirlsEngine/tests/fixtures/calibrated-connection-weight-edit.json'
& $app --identity
& $app --connection-edit-smoke build/connections/edit-replay --connections-draft $fixture
```

## Simulate a draw

Open **Simulate draw** with a scene loaded. The first run uses scene Format,
seed `0`, and Normal temperature. Choose **Domain** to vary another supported
scalar scene field or one active actor's field. Every catalog choice in the
selected field enters the pool. Optional actions also offer **No selection**.
The SDK limits a draw to 64 alternatives. Fields over that limit are shown
unavailable. Every alternative starts from the same active draft with one
assignment. The Engine evaluates that draft's locks and scene restrictions.

Enter an unsigned 64-bit **Seed** and click **Temperature** to cycle through
Low, Normal, High, and Chaos. **Repeat draw** uses the current inputs, including
the saved preference revision loaded by Calibrate. The same inputs reproduce
the result. **Clear draw** removes the overlay while keeping the seed,
temperature, and domain. Reload the saved preferences in Calibrate to use a
change from another session. The draw leaves the scene, saved preference file,
and any pending edit intact. Only the Engine's scene and connection operations
run during a draw.

**Inspect alternatives** shows the Engine's status, score, probability, and
restriction reasons where available. An unresolved domain or a domain with all
alternatives blocked yields no sample. Probabilities belong to alternatives.
Connections show their saved weight and the owner and scope of each instance.

- **Green** marks preference instances that contributed to the sampled alternative.
- **Yellow** marks instances that contributed to an eligible alternative without
  contributing to the sample.
- **Red** marks a saved pair involving the varied choice when its other endpoint
  is already effective and the Engine's pair probe confirms a restriction on
  the same owner and field as the blocked alternative. Some alternative reasons
  have no confirmed pair and are shown in the alternative details only.
- **Gray** includes unscored saved pairs and catalog relations incident to the
  tested choices. Use **Show unevaluated connections** to include them.

If a connection participates in several alternatives, its graph color uses
chosen, eligible, then blocked precedence. Its inspector lists each reported
instance of participation. The graph draws to visible representatives of folded
endpoints. **Frame connections** fits the current overlay, and connection
details can focus either endpoint.

