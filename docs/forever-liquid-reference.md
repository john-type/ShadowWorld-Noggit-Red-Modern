# Forever 71037 native liquid reference

The reference reads original Azeroth assets and generates independently labeled research candidates. The production exporter continues to preserve verified native water and reject edits that require unverified regeneration. The provisional Windows dry-terrain baseline and separate client acceptance checks are recorded in the [Phase 2 guide](forever-phase2.md#verified-windows-dry-terrain-baseline).

## Reproduce the analysis

Use Python 3.10 or later and the original Azeroth WDT, ROOT ADTs and terrain LOD ADTs listed in the [71037 manifest](../tests/fixtures/forever-liquid-reference-71037.json). The manifest records filenames, FileDataIDs, SHA-256 hashes, and selected fixture types. Use the [Forever asset extraction procedure](forever-azeroth-export-validation.md) with the manifest's FileDataIDs and the `wowf` 1.60.1.71037 build. The files stay outside Git. The measured corpus has 34 tiles: 28 with PBR water, three dry controls and three legacy magma controls. It includes ocean, lake, river, sloped and overlapping authored layers, and 15 complete groups of four adjoining tiles.

```powershell
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Liquid71037 --terrain-lod --json C:/NoggitLab/liquid-analysis.json
python -B tools/inspect_forever_liquid.py generate --assets C:/NoggitLab/Liquid71037 --tile '31,26' --tile '32,26' --output C:/NoggitLab/liquid-candidates.json
```

The tool verifies every asset hash and checks each ROOT and LOD FileDataID against the WDT's MAID table. Use `--tile X,Y` repeatedly to select report rows while retaining the other authenticated tiles as neighbor inputs. A version-1 manifest with fewer entries can describe a partial neighborhood. Missing neighbors produce unknown apron samples. When both neighboring candidates are selected, the sidecar reports matching and differing channel words and counts the unknown samples separately. Existing report files are protected, and the generator writes JSON sidecars only. Include `--terrain-lod` for exact stock terrain-contact measurements.

The report records both decoded comparisons and byte-for-byte matches. In ordinary `generate` mode, MLLD uses the archived MH2O depth plane and MALP byte replay uses archived rectangles and tessellation fields. Use `generate --authored` for a separate candidate that rebuilds depth from terrain and the active liquid layers, with no access to the archived derived data during generation.

## Authenticated stock results

| Component | Observed on 1.60.1.71037 | Remaining verification |
| --- | --- | --- |
| MH2O vertex depth | Reproduced all 188,568 authored depth bytes across 2,328 layers with decoded height and depth. For non-ocean layers, the candidate uses the nonnegative water-minus-terrain vertex gap, scales by 9 in binary32, floors, and saturates to a byte. For ocean, a positive gap uses binary32 division by 7, multiplication by 12, flooring plus one, and saturation. The magma controls have no authored depth plane. | Extend the sample to other liquid types and use independent edited fixtures to test rounding, saturation and source-height ownership. |
| MH2O attributes | Reproduced all 1,373 authored records and the omissions on 849 fully saturated ocean chunks. Fishable if any active layer is ocean or clears its four terrain corners by more than one yard. Ocean fatigue/deep follows any active ocean layer with a saturated depth corner. | The corpus does not distinguish strict from inclusive comparison at exactly one yard. Test explicit threshold and introduced layers. |
| MLLD depth, visibility and encoding | All 31 wet payloads matched byte for byte, covering 116,585 visible cells. Visibility is the union of active masks. Depth uses the first active layer and a floor-average of its authored depth vertices, using only the applicable vertices on the outer tile edge or corner. Legacy magma's MLLD depth is zero. Native RLE uses fill runs from length two and a separately encoded terminal singleton. | Verify independently authored changes and other materials. MASD can appear on a legacy liquid mesh without MALP. |
| MASD seed locations and sign | On 28 PBR tiles, the candidate matched 479,472 of 479,472 testable zero-seed decisions and all 471,979 testable nonzero wet signs. The candidate uses the highest active northwest water-corner height. Its sign test compares that height against the lowest of the four ROOT corners. A seed also requires zero depth. | There are 8,400 untestable apron samples in these PBR windows. This corpus cannot isolate the center's role in sign and seed eligibility. Do not infer missing neighbors as dry. |
| MASD distance and direction | Given the stock-selected zero-distance seed, binary32 length and angle followed by binary16 encoding reproduce all 435,600 PBR vector pairs on the 25 tiles with seeds. Three fully wet ocean tiles have 52,272 additional samples with distance +65,504 and direction +0. Exact nearest with x-first ties reproduces 435,481 distances and 428,845 directions. Jump flooding reproduces 435,496 and 428,860, respectively. | No tested selection rule reproduces every stock seed assignment. Resolve distance-propagation order and ties before treating the distance or direction sidecars as native results. |
| MASD depth and dense surface | The depth candidate takes the highest active northwest height minus the highest of four ROOT corners and center, clamped at zero. It matches 529,142 of 529,148 known samples, with all six differences exactly at binary16 midpoints. The highest active northwest water height matches all 122,209 known active surface samples. Extending from the nearest active cell matches 360,863 of 361,046 PBR samples outside active coverage. Of the 183 differences, 98 have another equally near active cell with the stock height, and only 18 are on the two-cell apron. | Determine the source of the midpoint differences and the dense-height extension's tie or non-nearest rule. Direction's selected shore seed generally has a different role from the dense surface source. |
| MALP coverage and tessellation | All 169 stock PBR rectangles tightly and exclusively partitioned the first active layer map and reproduced the relevant water height bounds. The independent partition matched 22 of 28 tiles. All 43 unique cross-tile matching edges and all 240 internal patch contacts agreed on the opposite edge factor. All 676 corner values equaled the maximum incident edge level, including edges that pass through the corner at a T-junction. | Derive the six complex subdivisions and how the four edge factors are selected. The corner rule needs authoritative incident edge levels, including neighbors. |
| Neighboring tiles | Measured 78 cardinal or diagonal relationships. All 20,528 comparable samples had identical overlapping MASD depth words. Surface matched on 12,140, direction on 4,042 and distance on 3,920. For directly shared MH2O vertices on matching liquid keys, all 2,966 comparable depth bytes agreed, and 2,904 of 3,010 decoded heights agreed. | Treat the depth overlap independently from window-local sign, direction and surface values. Verify water authored across tile boundaries with complete neighboring inputs and layered ownership. |
| Native terrain LOD | All 34 tiles selected the same measured orientation. All 116,585 authored centers had a consistent ground projection at each LOD. Stock ROOT and LOD disagreed on which side of the same active upper-left liquid datum the center fell on at 14,320, 7,075, 3,610 and 394 cells from LOD 0 through 3. Finite projected skirt contacts touch 3,859 distinct authored cells at levels 0–2 and zero at level 3. | Center and projection results measure file geometry. Clip crossings against the actual surface over sloped and layered cells before predicting rendered visibility or authorizing publication. |

The measurements use x-fast indexing for the 132×132 MASD raster, an interior offset of two cells, and a four-sample overlap for cardinal neighbors. For a diagonal neighbor, the overlap is 4×4. Where two known neighbors disagree in a window-dependent channel, preserve both readings in the investigation. [ADT/v18 native format reference](https://wowdev.wiki/ADT/v18)

## Independent holdout and follow-up results

The independent 41-tile set was selected for discriminating geometry before evaluating the new hypotheses. It has 36 wet and five dry tiles, 154,586 active cells, 7,149 cells with overlapping liquid layers, and 800 sloped cells. It includes a sea-to-river transition, overlapping river and lake water at different elevations, sparse shore tiles, adjacent dry controls, and a large coastal neighborhood. The WDT identifies the original ROOT and LOD pairs. The new manifest also authenticates CASC content keys and sizes and supplies verified LiquidObject layouts for newly sampled selectors. Additional neighbor pairs were used separately to test missing context. [Corpus files and reproduction commands](forever-liquid-corpus-reproduction.md)

### Depth and visibility

Rebuilding PBR MH2O depth from authored geometry reproduces all 188,568 discovery samples and all 211,146 held-out samples referenced by an active cell. Of 49,836 unreferenced held-out samples, 63 differ, all where the archived byte is zero. Another 18 unreferenced samples are nonzero in the archive. The candidate reports the distinction and continues computing the same physical gap at unreferenced vertices. All 36 wet held-out MLLD payloads and 2,567 MH2O attribute records match after regenerating depth. The 28 discovery PBR MLLD payloads also match with regenerated inputs. Legacy magma remains covered by the existing archival comparison.

Azeroth 34,37 in the neighbor supplement supplies a second MLLD framing control. It has encoding 3, an 8,590-byte RLE depth stream, 2,048 bytes of raw visibility and two zero pad bytes. All 6,537 active cells agree with decoded visibility. Its visibility would take 2,544 bytes after RLE, so the reference selects raw visibility when shorter and reproduces the authenticated payload byte for byte. Exact-length ties and other header flags still need stock evidence.

### MASD shore seeds and dense extension

The held-out zero-seed and nonzero wet-sign rules matched all 609,704 and 597,860 testable samples respectively. The distance and direction encodings reproduce all 609,840 held-out vector pairs once the selected seed is known. Seed propagation remains underdetermined. In the 35 held-out seeded tiles, 629 seed pairs win in both directions at different pixels where both seeds are exactly nearest. This rules out a fixed global ranking of seeds for ties. The stock chooses a strictly farther seed at 6,338 held-out pixels. On 32,39 the farthest observed excess was 3.3324 raster cells. This also rules out interpreting every residual as a half-precision representation tie.

| Propagation candidate | Discovery PBR distances / directions out of 435,600 | Holdout distances / directions out of 609,840 |
| --- | ---: | ---: |
| Exact Euclidean nearest, x/y ascending | 435,481 / 428,845 | 609,520 / 601,855 |
| Jump flooding with retained binary16 incumbent distance and a final stride-one pass | 435,499 / 430,103 | 609,371 / 603,469 |

Sweeps tested pass schedules, stencil shapes, coordinate visitation, tie order, edge clamping and in-place propagation. The retained-incumbent hypothesis trades better held-out direction agreement for worse distance agreement. Whole-window nearest search scored by rounded binary16 distance performs worse. The sidecar keeps the exact Euclidean baseline and reports the alternative for comparison. Different window inputs must remain explicit.

For dense heights, selecting x ascending and y descending among equally near active cells reduces the discovery residual from 183 to 119, with no new discovery failures. On the frozen holdout it improves 8,144 mismatches to 8,001 of 449,245 outside-active samples. Adding seven authenticated neighboring pairs reduces the same 41-tile comparison to 3,171. For three now-complete windows, the residuals fall from 2,800 to 1 on 35,38, 921 to 3 on 36,38, and 1,096 to 1 on 37,38. Those remaining samples all have tied nearest sources. The diagnostic identifies where an unknown apron owner could provide an equal or closer source. This supplies an uncertainty bound, and the measured reductions verify the effect for the newly supplied neighbors.

The six discovery depth mismatches occur at exact binary16 midpoints and reduce to four physical ROOT cells. The holdout adds nine exact midpoint differences and four near-midpoint differences. Native rounding sometimes chooses the higher word and sometimes the lower word. Recombining the stored ROOT base and relative samples in binary64 corrects none of the 19. Allowing the range of source heights that could have rounded to each stored binary32 MCVT offset admits all 19 archived depth words. That makes earlier precision loss a viable explanation. It cannot reconstruct the original input heights or establish the offline authoring order. Generated words continue to use nearest-even rounding from the stored heights.

### MALP subdivision and edge factors

For a rectangle of width `w` and height `h` in grid cells, its candidate base edge level is `7 − v₂(gcd(w,h))`. Here `v₂` is the power of two dividing the two lengths. Connect opposite edges on the same physical line when their intervals have positive overlap. Assign the maximum base level across the connected edge group. Corners take the maximum level of all incident edges, including pass-through edges at T-junctions.

Every completely observed original edge and corner agrees (653 edges and 634 corners). With five authenticated neighbors, all 676 original edge slots and all 676 corner slots agree. The independent holdout reproduces all 903 edges and 859 corners with complete context. Incomplete context yields lower bounds. No sampled lower bound overestimates the corresponding stock level. The authored candidate reports those bounds without emitting MALP bytes.

Subdivisions remain unresolved. The independent partition reproduces 22 of 28 discovery layouts and 26 of 36 holdout layouts. Five original misses and four held-out misses cannot be produced by recursively cutting complete axis-aligned rows or columns, even with arbitrary cut positions. Rearranging the cut order cannot recover those cases. A largest-exclusive-rectangle heuristic solves none of the missed whole layouts. All original and held-out MALP patches still agree with first-active masks, exclusive coverage and observed height bounds. A native generator needs non-slicing partitions, record ordering, and the verified edge and corner rules applied to their full neighborhood.

### Stock terrain versus liquids

For the independent holdout the shared-datum disagreements from LOD 0 through 3 are 19,299, 11,159, 5,947 and 628. Of these, 19,241, 11,115, 5,914 and 607 still put the two ground heights strictly on opposite sides of the highest authored water-corner bounds. Five authored water centers on 37,40 have a verified ROOT hole and no covering terrain face at any LOD. The paired file facts show that native terrain can disagree with ROOT under authored water. The choice of surface, depth, and clipping data remains a client verification target. [Stock walk-through and Windows static-analysis setup](forever-liquid-client-verification.md)

## Controlled authored edit

The same source edit now has an isolated native ROOT/LOD experiment. Its separate report records all changed terrain faces and liquid words, and the emitted pair carries a non-native-exact MASD propagation result for client testing. [Native shoreline experiment and reproduction](forever-shoreline-experiment.md)

`--edits` implies `--authored`. Save the JSON below as `C:/NoggitLab/shoreline-center.json` and generate stock and edited sidecars into previously unused paths.

```json
{
  "formatVersion": 1,
  "terrain": [{"tile": [31, 26], "x": 29, "y": 45, "height": 0.25}]
}
```

```powershell
python -B tools/inspect_forever_liquid.py generate --assets C:/NoggitLab/Liquid71037 --tile '31,26' --authored --output C:/NoggitLab/shoreline-stock.json
python -B tools/inspect_forever_liquid.py generate --assets C:/NoggitLab/Liquid71037 --edits C:/NoggitLab/shoreline-center.json --output C:/NoggitLab/shoreline-edited.json
```

The coordinate grid uses integer half-cells from 0 to 256. Even/even identifies a cell corner and odd/odd identifies its center. A shared corner is applied to every owning MCNK and ADT in the authenticated inputs. For a border edit the WDT identifies any mandatory adjacent tile. To inspect how a changed apron affects an otherwise unedited tile, name that tile explicitly with `--tile`. The optional `liquids` list addresses layers by zero-based ROOT record index and allows an explicit integer `mask` and either `height_delta` or a full row-major `heights` list. Terrain edits leave authored masks fixed.

In stock 31,26 the flat ocean cell `(14,22)` has a 0-yard surface, a highest terrain corner near −0.581871, and a center near −2.704412. Raising only its center to 0.25 changes that cell from positive depth to a zero-depth shore seed. Its predicted MASD distance and direction words become zero. The reference shows 252 to 253 total seeds and 5,533 visible MLLD cells in both runs. The candidate MLLD bytes, MH2O attributes, MH2O vertex depth and MALP geometry stay equal between the two sidecars. This exercises the center's contribution to the reference without altering water authoring or publishing client files. The synthetic suite independently covers the reverse edit, fully submerged changes, sloped and layered water, and a shared ADT border.

## Verification before native writes

1. Complete the source neighborhoods for the remaining dense-height and seed-propagation witnesses. Test native distance ordering, half-precision write stages, and more near-threshold depth controls. Retain mismatches that are compatible with lost input precision for comparison with client or authoring evidence.
2. Establish a native, non-slicing MALP decomposition and deterministic record order. Validate empty and layered boundaries, long connections, and the edge and corner rules with complete neighboring coverage.
3. Use the isolated, fully authenticated 31,26 control to establish the first client result. Its receipt accounts for all affected MH2O, MLLD, MASD, MALP, terrain LOD and seam data. The lab records the remaining propagation uncertainty and keeps the production validation path intact.
4. Verify the corresponding stock and experimental tiles in an isolated 71037 client at near and distant detail levels. Confirm shoreline, fog/depth shading, culling and continuity with separate clips. A passing decoded file comparison alone is insufficient for enabling native liquid writes.

## Regression commands

```powershell
cmake -S tests -B build-forever-phase2-tests '-DNOGGIT_FOREVER_LIQUID_REFERENCE_DIR=C:/NoggitLab/Liquid71037' '-DNOGGIT_FOREVER_LIQUID_HOLDOUT_DIR=C:/NoggitLab/LiquidHoldout71037'
ctest --test-dir build-forever-phase2-tests -C Release -R 'forever_liquid_(reference|holdout)' --output-on-failure
```

The ordinary test exercises synthetic wire formats, authored edits, coordinate alignment, candidate labeling, and read-only file handling. The optional discovery test verifies the original assets and runs the full report including terrain coverage. The holdout test authenticates the independent set and checks its geometry and depth counts. With both corpora enabled, Linux passed 45 portable tests and 55 Qt 5.15.2/OpenGL tests. See the [Phase 2 guide](forever-phase2.md#verified-windows-dry-terrain-baseline) for the separately verified Windows dry-terrain baseline.
