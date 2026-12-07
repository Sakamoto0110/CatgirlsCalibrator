# Authored relations

## Create and inspect

Select an origin in the semantic explorer and choose **Add manual link** in **Inspect**. The composer remains open while you browse to the destination. Select it and click **Use selected vertex as destination**. Enter a title or short description, choose a relation type and direction, optionally add an intensity and annotation, and click **Save link**.

Choose **Authored links** under **Tools** to open the library, including entries with unresolved endpoints. The selected vertex's inspector counts and groups its incident relations by direction. Reciprocal directed records appear in separate lists. A directed self-link appears in both directed lists with the same ID. **All**, **Imported**, and **Authored** control which rows and highlights are visible. Selecting a row shows the exact endpoint IDs and the JSON locations of resolved vertices. Use **From** and **To**, or **Endpoint A** and **Endpoint B** for an undirected record, to navigate to the endpoint. **Clear relation selection** returns to the previous list. **Edit link** changes text, direction, or either endpoint while retaining the relation ID. **Remove link** opens an inline confirmation. Selection, editing, following endpoints and filtering retain the camera pose. **Focus** remains an explicit camera action.

Authored links record explicit user assertions. The application keeps them separate from imported edges, template conditions, configuration validity and the imported uniform weight. Cycles and self-links are supported.

The CatgirlGraphEngine DLL identifies contradictory authored assertions by
canonical endpoint and direction. It also checks proposed endpoint changes.
An unresolved endpoint can retain its exact ID on its original side of an
existing link. The Explorer displays the diagnostics and owns the overlay
file, edits, and recovery copies.

## Persistent overlay

The default Windows path is %LOCALAPPDATA%\CatGirlGraphExplorer\manual-links.json. The file is created on the first successful change. Launch the same executable with --overlay <file> to open a separate overlay or review a recovery copy.

The root object has schema set to catgirl.manual-links/2, datasetSha256 set to the lowercase SHA-256 of the dataset that initialized the overlay, and links as an array. Each link has the following fields.

| Field | Format |
| --- | --- |
| id | Stable lowercase UUID, independent of array order |
| from, to | Full canonical vertex IDs |
| type | association, compatible, incompatible, requires, prefers or similar |
| direction | directed or undirected. An undirected association occupies one record. |
| description | Required single-line UTF-8 title or short description, up to 160 bytes |
| intensity | Optional normalized value from 0 through 1 |
| note | Optional single-line UTF-8 annotation, up to 640 bytes |
| origin | manual |
| datasetSha256 | SHA-256 of the dataset loaded when the link was created |
| createdAt, updatedAt | UTC timestamps with millisecond precision |

The prior manual-link schema is read as an unscored association overlay. See [catalog evolution](catalog-evolution.md) for the compatibility and identity rules.

An overlay keeps the digest of its original dataset and a digest per record. Loading a different dataset triggers a revision notice and rechecks both endpoint IDs. An unresolved record retains its original ID and fields. You can inspect it, explicitly choose a replacement endpoint or remove it. Shared values resolve to the same graph IDs from any consumer of the list.

## Saving and recovery

The Explorer uses an exclusive sibling lock during a save. It compares the on-disk bytes with the last loaded or saved version, writes and flushes a sibling staged file, then atomically replaces the overlay on the same volume. An invalid or unsupported file opens read-only and is preserved byte for byte.

A save failure leaves the changes pending in the running app. The inspector provides **Retry save** and **Discard pending changes**. When a file can be written, it also displays the recovery copy path. The recovery copy is a complete overlay document that can be reviewed with --overlay <file>. If a competing instance changed the file, review and reconcile the two versions explicitly. If recovery cannot reach disk, the application keeps the window open until pending changes are saved or explicitly discarded. A temporary sibling with the .pending suffix can also contain the fully staged payload after a failure or interruption.
