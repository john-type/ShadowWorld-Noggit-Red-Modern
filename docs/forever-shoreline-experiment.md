# Azeroth 31,26 experimental shoreline export

The isolated experiment produced a structurally validated ROOT and LOD pair for Forever **1.60.1.71037**. It raises the single ROOT center at half-cell `(29,45)` from `−2.7044119834899902` to `+0.25` yards. The candidate preserves the authored ocean cell at `(14,22)`. The production export path still rejects this change, and `075765be` remains the provisional Windows dry-terrain baseline. The only uncertain generated liquid fields in this experiment are MASD distance and direction. [Complete before/after comparison](forever-shoreline-31-26-comparison.json) · [Windows client acceptance](forever-shoreline-client-acceptance.md)

## Reproduce the isolated pair

The preserved pair now has a machine-readable publication manifest for CASCEditor. It pins both replacements, the 22 verify-only controls and the evidence required for rollback. [Publication manifest and handoff](forever-shoreline-publication.md)

Extract the 24 original assets in the pinned manifest into one external directory. The lab checks the build manifest, WDT tile presence and MAID FileDataIDs, CASC content keys, lengths, and SHA-256 values. This authenticates the target, its eight ROOT/LOD neighbors, WDT, WDL, occlusion, and the target TEX0, OBJ0 and OBJ1. WDL and occlusion use the regular Forever horizon routines as independent preservation checks. All changes stay in the experimental directory. [Pinned assets and build provenance](../tests/fixtures/forever-shoreline-experiment-71037.json) · [Read-only CASC extraction](forever-azeroth-export-validation.md#export-the-original-assets)

Build the standalone terrain helper from the test project. This target is separate from the Noggit executable. Use Python 3.10 or newer. The example takes the same Windows x64 toolset as the Phase 2 build. [Pinned Visual Studio configuration](forever-windows-build.md)

```powershell
cmake -S tests -B build-shoreline -G 'Visual Studio 18 2026' `
  -A 'x64,version=10.0.26100.0' -T 'v143,version=14.44' '-DCMAKE_POLICY_VERSION_MINIMUM=3.5'
cmake --build build-shoreline --config Release --target forever_shoreline_terrain
python -B tools/probe_forever_shoreline.py --assets C:/NoggitLab/Shoreline71037/stock --terrain-tool build-shoreline/Release/forever_shoreline_terrain.exe --output C:/NoggitLab/Shoreline71037/candidate --emit-experimental
```

Use a directory name that does not already exist, with an existing parent directory. With `--emit-experimental`, the lab stages `azeroth_31_26.adt`, `azeroth_31_26_lod.adt` and `comparison.json` together. The default writes the comparison only. A failed check leaves no published pair. The JSON contains the original and generated hashes, changed native sections, all changed ROOT and MASD samples, the removed and added terrain triangles, changed projected half-cell heights and per-neighbor apron comparisons. Original assets and generated ADTs stay outside Git. [Recorded experiment receipt](forever-shoreline-31-26-comparison.json)

## ROOT, LOD and companion findings

Only ROOT MCNK `(1,2)` changes. Its base-height word, header, subchunk sizes and hole flags remain byte-identical. The experiment writes MCVT word `0xc0d40613` at vertex `117` in place of `0xc119484f`. Decoding from the stock base gives exactly `0.25`. It recalculates the normal at that center and four adjacent corners using the local triangle fans, preserving every other MCNR byte, including the native 13-byte tail. Fine ROOT geometry changes from zero to about **0.2644 square yards** above the flat water surface within the authored cell.

LOD grid slot `19471` was present in stock and unreferenced by all original ground faces and skirts. The experimental helper applies the same per-level terrain error limits as Noggit, using the original MLVH surface as the starting point. Each of levels 2 and 3 splits two stock faces into four. Levels 0 and 1 keep their stock surfaces because this edit falls within their existing error limits. The independent comparison checks the replacement patch boundary, clockwise winding, range sizes, height minima and maxima, and exact interpolated half-cell samples. All eight border directions, all 119 skirt base mappings and every stock skirt triangle and height are preserved. The helper revalidates the rebuilt native quadtree and index ranges.

| Stored LOD | Ground triangles before → after | Ground at the edited center before → after | Maximum introduced height error / limit |
| --- | ---: | ---: | ---: |
| 0 | 170 → 170 | `4.142285 → 4.142285` yd | `2.954412 / 8` yd |
| 1 | 873 → 873 | `−2.453177 → −2.453177` yd | `2.954412 / 4` yd |
| 2 | 2,631 → 2,633 | `−2.453177 → 0.25` yd | `1.802118 / 2` yd |
| 3 | 17,883 → 17,885 | `−2.602121 → 0.25` yd | `0.102291 / 1` yd |

Within the refined faces over flat authored ocean, the terrain area above sea level increases from `21.6294` to `40.1259` square yards at level 2, and from `0.6375` to `4.6074` at level 3. Those values describe exact triangle/sea-plane clipping and expose the effect of coarse stock terrain on the expected transition. The fine ROOT footprint is much smaller. Static geometry does not determine which representation or liquid shading the client draws at a given camera distance. [Client comparison and pass criteria](forever-shoreline-client-acceptance.md)

`MLVH`, `MLLL`, `MLND`, `MLVI` and `MASD` are the only changed LOD chunks. Neither terrain nor water/object header bounds needed a new value. `MH2O`, `MLLD`, `MALP`, WDT, WDL, occlusion, TEX0, OBJ0, OBJ1 and all neighbor assets stay byte-identical. Independent regeneration matches all 8,019 authored MH2O vertex-depth bytes, 99 attribute records and the complete MLLD. MALP still uses the original first-active liquid geometry, water bounds and tessellation. [Exact chunk sizes, payload digests and topology](forever-shoreline-31-26-comparison.json)

## MASD propagation and certainty

Only the target MASD window can sample the changed center. All 17,424 stock depth words in that window reproduce. The changed sample is raster `(16,24)`, row-major index `3184`. Its scalar depth changes from `0x38a8` to `0x0000`, with only one possible binary16 word on each side of the edit after accounting for stored MCNK height precision. It becomes a shore seed because the center reaches above the ocean plane while every corner remains below it. The wet-sign and dense-height inputs stay the same. There are 252 original seeds and 253 after the edit.

Nine propagation models agree on the same sparse word delta and match the observed stock predecessor at each of those samples. For the lab pair, that changes 40 distance words, 45 directions, one depth word and zero dense height words. Only 139 MASD bytes differ. Four cardinal overlaps have 528 compared samples each and four diagonal overlaps have 16 each. Every target apron word remains identical, so all inherited cross-window agreements and disagreements are preserved. The report lists the exact old and proposed words in the interior raster rectangle `(16,9)` through `(32,24)`. [Per-window audit and sparse delta](forever-shoreline-31-26-comparison.json)

The unchanged stock bytes cannot uniquely identify the native added-seed behavior. The added seed is strictly nearer at 40 candidate pixels and ties at 14. The selected models choose it at five of those ties. A wider local jump-flood sweep found four distinct footprints that also match their separate changed stock predecessors. At raster `(24,19)`, for example, the selected direction changes from `0xb878` to `0xbc0c` with no distance-word change. This is exactly the kind of tie that requires native evidence. The receipt states `native_exact: false`. Treat a successful client load or visual comparison as evidence for that candidate's behavior only. [MASD comparison implementation](../tools/forever_liquid_reference/shoreline.py)

## Parallel MALP research

The audit rules out assembling whole first-active MH2O records or whole monochrome row/column runs as a general subdivision rule. The original rectangles split 143 of 2,152 first-active records and 239 horizontal and 505 vertical runs. The independent holdout splits 199 of 3,061 records and 570 horizontal and 480 vertical runs. Even restricting runs to one MCNK leaves splits. Native patch order matches the first authored cell scan in only 6 of 13 original and 7 of 18 holdout multi-patch tiles. This keeps general non-slicing subdivision research open. The single 31,26 MALP rectangle and its dependencies are unaffected by the controlled center change. [Subdivision diagnostics](../tools/forever_liquid_reference/patches.py) · [Native liquid reference results](forever-liquid-reference.md)

## Client and regression acceptance

The authentic fixture regression produces the pair, reparses it independently, matches the report-only path and tests refusal of a bad hash, existing output or missing terrain helper. Set `NOGGIT_FOREVER_SHORELINE_FIXTURE_DIR` to the exact asset directory and run `ctest -R forever_shoreline_experiment_71037 --output-on-failure`. Linux passed all 45 portable tests and all 55 Qt 5.15.2/OpenGL tests with software rendering and the exact fixtures. Live Windows rendering remains pending. Qualify an isolated and reversible asset publication path, then follow the stock, candidate and rollback passes with a clean client launch each time. Record near geometry, distant LOD transitions, water shading and the unchanged seams. [Exact client acceptance sequence](forever-shoreline-client-acceptance.md)
