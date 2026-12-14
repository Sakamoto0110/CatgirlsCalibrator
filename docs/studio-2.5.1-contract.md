# Studio 2.5.1-B Body Morphology

Body Morphology is in the Character tab of the experimental Studio scene
editor. It uses the existing height, build and proportions controls and
adds eight optional dimensions. Set them separately for each character.
The preview places selected values in the corresponding participant's
`Body morphology` line. A character with no specified dimensions has no
such line. A suspended character retains values and locks in the document.

## Shared catalog and scene contract

The schema identifiers remain `catgirl.scene-catalog/1` and
`catgirl.scene-draft/1`. The authoritative option IDs and English fragments
are in `catalog.json`. The fields have `character` scope in `scene25.json`.
Each value is a single canonical string in
`characters[characterId].attributes[field]`. Omission and `notset` have the
same composition meaning. An explicit `notset` can be saved, copied, or
locked. IDs are qualified by field, so `bustSize.medium` and
`hipWidth.medium` are distinct choices.

| Character field | Options in addition to `notset` |
| --- | --- |
| `height` | `petite`, `average`, `tall` |
| `build` | `slender`, `average`, `athletic`, `soft`, `sturdy` |
| `proportions` | `realistic`, `anime`, `stylized` |
| `bustSize` | `small`, `medium`, `large` |
| `gluteSize` | `small`, `medium`, `large` |
| `hipWidth` | `narrow`, `medium`, `wide` |
| `waistShape` | `straight`, `defined`, `pronounced` |
| `thighThickness` | `thin`, `medium`, `thick` |
| `muscleDefinition` | `soft`, `toned`, `athletic`, `muscular` |
| `shoulderWidth` | `narrow`, `medium`, `wide` |
| `legProportion` | `short`, `proportional`, `long` |

`height` describes overall stature. `build` describes the overall frame.
`proportions` describes the adult head-to-height ratio. The other fields
control only their named region or quality. A wide hip span and small
bust are compatible. A large thigh circumference does not specify body
fat. Keep all 11 axes independent when projecting an instance or building
constraints. Each character owns their own selections. The Studio editor
continues to support up to two active characters and the shared document
and Core support N.

The eight added variables are `sceneOnly` identity fields, with no free
text value. For the three existing axes, `sceneText` supplies neutral
wording for 2.5 and `en` remains the legacy wording. The existing adult
identity and garment coverage instructions apply. Chibi in 2.5 is a
rendering treatment. It leaves anatomy to the selected body dimensions.
Garment cut and fit refer to the garment and explicit body measurements
take precedence over shape implied by clothing, pose or rendering style.

Characters may lock dimensions with the existing bare field ID or
`attributes.<field>` lock paths. Selective copy transfers only chosen,
unlocked properties to the destination. Copying an unspecified scene-only
dimension clears a destination choice. Pose and outfit presets preserve
body identity. Favorites and queued jobs keep their serialized character
attributes. Queued prompt text and per-actor values are captured together.

## Catalog revision and compatibility

Current catalog reference
`sha256:06d7d284938c7115796d4ff76045318b692bd0d4c303eadba8e32e99430a667e`.

| File | SHA-256 |
| --- | --- |
| `catalog.json` | `99ac1110b61d4c6bf02dc67020c6ef50f7030f351b465bbbe9f9b5dae2f839f4` |
| `outfits.json` | `1f69509f9a00d2df3870ea3147382e308f6dabcfbc784516a2f37ab64df19ebd` |
| `prefabs.json` | `5dfaf8ddd373ec837a3b67fc1dbe265cebe70b13b456a19e4e3254414299538a` |
| `scene25.json` | `bb0c10bd682769bc2e695c983db3906a9e4cac48da6a347da016bbe3d868d43f` |

To reproduce `catalogRef`, sort the four filenames ordinally, concatenate
`filename=lowercase-sha256\n` for each, hash those UTF-8 bytes with
SHA-256 and prefix `sha256:`. The original 2.5 reference
`sha256:0e8faedfe1d6f5a5ac3aba7440940c8c35e4b55cb320d720a81d0a4e12cc8bcf`
is accepted by Studio and rebased on open or composition. All stored
fields, choices, locks and extensions survive that remap. Other catalog
references still require a compatible revision.

A compatible 2.0 import with one active participant uses the exact
original prompt. An explicit choice on any new axis uses scoped 2.5
composition for that import. Clearing the last new axis restores the
legacy prompt if the draft remains legacy-compatible. The original
selection is preserved under `legacy.source`.

## Offline validation

| Check | Result |
| --- | --- |
| Individual Body Morphology mutations | 282 across one, two and three active characters. Each probe compares the full prompt outside the changed participant's morphology line and checks the other dimensions in that line. |
| Morphology behavior | 21 checks covering unspecified values, zero active actors, selective copy, locks, chibi, garment profiles, serialization, and legacy or foreign catalog references. |
| Wardrobe audit | 257 templates, 212 property options and six profiles. No template required a body axis. Rendering a piece with all dimensions changed produced identical garment text. Fit terms such as fitted waist, mid-thigh hem, high-leg cut and opaque coverage are garment construction or coverage. |
| Prior 2.5 audit | 776 contextual cases with 754 emitted, 368 dependency replays, 239 semantic independence checks, 14 target and pool checks, and 22 focused Core checks. |
| Legacy 2.0 | 208 exact prompts. Aggregate SHA-256 `c9f76df93f1fa4b99267b67750f43aa85994493dfa846c92992ce03542fd918b`. |
| Published WPF self-test | 20 Studio 2.5 and 16 expansion 2.0 checks. Real controls, clearing a selection, locks, favorite reload and the archived prompt and metadata from a simulated batch were tested. |

The context matrix and semantic mutation results match the previous
audit. The chibi wording is the only changed contextual prompt in that
comparison.

```powershell
dotnet build CatgirlsStudio.slnx -c Release
dotnet run --project tools/CatalogCheck -c Release --no-build -- --context-evidence publish/body-morphology/context.json --scene-evidence publish/body-morphology/scene-evidence
dotnet publish src/CatgirlsStudio.App -c Release --no-build --self-contained false -o publish/body-morphology/desktop
```

Run the published executable with `--fake --selftest <report-path>` and
fresh experimental `--data` and `--out` directories. The local handoff
contains the four input files, hashes, this contract and the offline
evidence. Explorer adoption and image fidelity with a real provider are
outside this delivery.
