# Forever 71037 liquid and terrain LOD verification

Authenticated Azeroth files show that fine ROOT terrain and coarser native terrain can fall on opposite sides of the same authored water. These are offline file measurements. This workspace had no authorized `wowf` 1.60.1.71037 executable, Ghidra installation, or ReVa connection. The stock rendering observations and client analysis below are pending on Windows. [Native liquid reference and asset extraction](forever-liquid-reference.md) · [Windows dry-terrain verification](forever-phase2.md#verified-windows-dry-terrain-baseline)

## What the stock files establish

The reference compares the center MCVT sample from each active ROOT liquid cell with the exact barycentric height of the native terrain face covering that point. It uses the 33,025-point MLVH terrain grid, MLVI indices and each MLLL draw range. Authored water masks and the highest active layer's upper-left height establish a common reference datum for both terrain paths. A datum is a reference point on a sloped layer.

For water interpolated from a layer's four corners, the height lies between its lowest and highest corners. For the pointwise highest of several layers, conservative bounds are the maximum of the layer minima and the maximum of the layer maxima. A center is counted as *strictly separated* when one terrain height lies below the lower bound and the other lies above the upper bound. The drawn layer, tessellation and material displacement remain client verification targets.

All 116,585 authored centers in the 34-tile reference had consistent ground face heights in each level. The table reports original file geometry for those centers.

| Level | ROOT only below datum | LOD only below datum | Total center disagreements | Strictly separated by corner bounds |
| --- | ---: | ---: | ---: | ---: |
| 0 | 12,600 | 1,720 | 14,320 | 14,181 |
| 1 | 5,361 | 1,714 | 7,075 | 6,916 |
| 2 | 2,303 | 1,307 | 3,610 | 3,479 |
| 3 | 186 | 208 | 394 | 363 |

At LOD 0, 6,198 datum disagreements occur where the bounds collapse to one water height, isolating the terrain difference from any slope in the highest water surface. The 139 disagreements that the corner bounds cannot separate need stronger surface evidence. MLLD visibility is an authored-mask measurement in this corpus. A visible bit can coexist with an above-water center or a zero depth byte. Terrain can cover other parts of the same cell, and rendering may depend on the material, view and loaded representation. [Reference decoder and coverage report](../tools/forever_liquid_reference/coverage.py)

The 41 held-out pairs contained 154,586 authored liquid centers. At each level, five centers on Azeroth 37,40 had no projected ground face. Their matching ROOT hole bits account for the gaps. Of the 154,581 comparable centers, 19,299, 11,159, 5,947 and 628 fell on different sides of the datum from levels 0 through 3. Of those, 19,241, 11,115, 5,914 and 607 were strictly separated by the same corner-bound criterion. [Held-out assets and DB2 layout manifest](../tests/fixtures/forever-liquid-holdout-71037.json)

To reproduce the corpus counts from a directory of authenticated source assets, run from the Noggit repository root. The report filename must be new.

```powershell
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Liquid71037 --terrain-lod --json C:/NoggitLab/liquid-terrain-baseline.json
python -B tools/inspect_forever_liquid.py analyze --assets C:/NoggitLab/Liquid71037Holdout --manifest tests/fixtures/forever-liquid-holdout-71037.json --terrain-lod --json C:/NoggitLab/liquid-terrain-holdout.json
```

The fields `opposite_sides_of_corner_height_range` and `datum_disagreements_within_corner_height_range` count subsets of the upper-left datum disagreement. `datum_disagreements_at_constant_height` counts disagreements where the corner bounds coincide. The report also counts closed-face point contacts and finite skirt segment contacts separately. Their projection establishes plan-view overlap. Vertical water intersection requires the skirt's upper and lower heights. The terrain exporter preserves native liquid and requires separate verification of protected terrain and skirt geometry. [Native reference format and fixture manifest](forever-liquid-reference.md) · [Protected skirt and seam verification](forever-phase2.md#the-198-height-windows-capture-and-a-protected-lod-skirt)

## Stock locations to capture

All center heights are in yards. Cells use zero-based local `(x,y)` in the 128×128 tile. The center in Noggit's `(x,z)` plane is `(tile_x × TILESIZE + (cell_x + 0.5) × TILESIZE/128, tile_y × TILESIZE + (cell_y + 0.5) × TILESIZE/128)`, with `TILESIZE = 533.33333` yards. These are editor coordinates. Use the stock map in Noggit to identify the landmark and match it in the Windows client. [ADT grid constants](../src/noggit/MapHeaders.h)

| Azeroth tile and cell | ROOT center | LOD 0 center | Authored highest water range | Stock MLLD visible/depth | What to compare |
| --- | ---: | ---: | ---: | ---: | --- |
| 31,27 at 110,31 | 14.725132 | 26.683253 | 21.192062 flat | 1 / 57 | ROOT is below and LOD 0 is above a flat lake. |
| 32,26 at 120,13 | 2.262436 | −9.330431 | 0 flat | 1 / 16 | The opposite direction on tide-level ocean. |
| 31,50 at 32,111 | 9.635666 | 31.533040 | 21.283798 to 21.284431 | 1 / 95 | Layered lake and sloped river with a clear height separation. |
| 33,49 at 120,67 | 61.515553 | 66.399261 | 60.966816 to 62.236931 | 1 / 5 | The ROOT center lies inside the water corner range. Observe before assigning the visible side. |
| 31,28 at 64,64 | Dry control | Dry control | No authored liquid | No liquid grid | Establish the appearance of ordinary distant terrain and transitions. |

The 31,27 lake has a second flat control at local `(123,41)` where ROOT is above the water and LOD 0 is below it. Its MLLD bit is visible with depth byte `0`. Use the manifest to identify each stock ROOT/LOD pair before comparing captures. [FileDataIDs and SHA-256 values](../tests/fixtures/forever-liquid-reference-71037.json)

## Windows stock rendering pass

1. Run the stock, unmodified 1.60.1.71037 client in your authorized test installation. Use the originals for the first pass and keep any project overrides outside that test. Record the active build and product, displayed graphics settings, resolution, location, camera height and viewing direction.
2. Start at the 31,28 dry control. Capture a fixed viewpoint, then approach and retreat along the same route. Repeat outdoors at the flat lake and ocean probes using the same camera angle where practical. Capture close terrain, distant terrain, and the transition in both directions. Let the view settle after moving. Keep view and liquid settings fixed during a run, then vary one setting at a time in another run.
3. At the river and layered probes, compare water boundaries, apparent depth, seams, and ground occlusion from above. Where normal movement allows, look toward the same bank from underwater. Capture screenshots or a short video on each pass and record visible changes, including a stable absence of a discrepancy. Camera distance and quality settings are useful observations. Assigning a precise MLLL level requires independent evidence.
4. Repeat a seam observation from both sides of the tile boundary. Use the previously authenticated 31,26 and 32,26 dry-terrain save to exercise an already supported edit separately from the stock comparisons. Confirm the surrounding water is stable after reopening and after a full client restart through its supported launch process. [Dry-terrain Windows acceptance sequence](forever-phase2.md#verified-windows-dry-terrain-baseline)

An eventual edited-liquid test should change one input at a time, starting with a flat, single-layer patch and matched unedited controls. Compare a shoreline crossing, underwater depth, a cardinal seam and a four-tile corner before testing overlaps and slopes. Treat a repeatable unexplained gap, clipped bank, exposed skirt, or stale result after reopening as a failed candidate. Research sidecars are for inspection. Use only a separately verified deployment path when a complete native candidate exists. [Research generation and current verification gates](forever-liquid-reference.md#verification-before-native-writes)

## Read-only Ghidra and optional ReVa setup

1. Install or unpack a Windows x64 JDK 25 and the official Ghidra 12.2 release on the analysis machine. Confirm `java -version` reports 25 for that JDK. Verify the official Ghidra ZIP checksum before extracting it, then run `ghidraRun.bat`. [Official Ghidra 12.2 release and SHA-256](https://github.com/NationalSecurityAgency/ghidra/releases/tag/Ghidra_12.2_build) · [Ghidra 12.2 Windows setup](https://github.com/NationalSecurityAgency/ghidra/blob/Ghidra_12.2_build/GhidraDocs/GettingStarted.md) · [Temurin JDK 25](https://adoptium.net/temurin/releases/?version=25)
2. Use File Explorer to copy the executable from your own authorized installation to `C:\NoggitLab\client-copy`. Confirm the active `wowf` 1.60.1.71037 build in the installation's `.build.info`, and record the executable's file metadata and SHA-256. Keep the copy and Ghidra project local and outside Git. Versions in the PE metadata can help distinguish files from the same directory.

   ```powershell
   Get-Content -LiteralPath 'D:\WoW\.build.info' | Select-String -SimpleMatch '1.60.1.71037'
   $foreverAnalysisExe = 'C:\NoggitLab\client-copy\WoW.exe'
   Get-Item -LiteralPath $foreverAnalysisExe | Select-Object Name, Length, VersionInfo
   Get-FileHash -Algorithm SHA256 -LiteralPath $foreverAnalysisExe
   ```

   Substitute the actual executable filename and your installation paths. Verify that the matching `.build.info` row is active and belongs to product `wowf`.

3. In Ghidra choose **File → New Project → Non-Shared Project**, then **File → Import File** and select the copied executable. Verify that the importer identifies a Windows x86-64 Portable Executable and selects the corresponding 64-bit language. Open it in CodeBrowser and run ordinary static analysis. Store notes in the local project. Leave the executable and the running client unchanged. [Ghidra CodeBrowser and analysis setup](https://github.com/NationalSecurityAgency/ghidra/blob/Ghidra_12.2_build/GhidraDocs/GettingStarted.md)
4. Ghidra alone is enough. For the optional Reverse Engineering Assistant, install the ReVa v7.3.2 extension ZIP built specifically for Ghidra 12.2 in **File → Install Extensions**. Restart and follow upstream's steps to enable its Project and CodeBrowser plugins. If using its MCP interface, keep it on the same trusted machine and connect through the default `http://localhost:8080/mcp/message`. Review tool scope and keep the analysis read-only. [Matching Ghidra 12.2 ReVa asset](https://github.com/cyberkaida/reverse-engineering-assistant/releases/tag/v7.3.2) · [ReVa install and local connection steps](https://github.com/cyberkaida/reverse-engineering-assistant/blob/v7.3.2/README.md#installation)

Start static analysis at terrain and water chunk dispatch. Search for the on-disk tags and references to the `132×132` MASD and `128×128` visibility grids, and check the call and data flow around each hit. A literal or a loop bound alone identifies a candidate. The parser must feed a corroborated texture, geometry, index, culling, or draw-selection consumer before assigning a behavior to that code. [Native chunk layout reference](https://wowdev.wiki/ADT/v18)

| Data | On-disk tag bytes as ASCII | Evidence to record |
| --- | --- | --- |
| MH2O | `O2HM` | Active mask and liquid material routing. Check which layer list and surface reach the near terrain consumer. |
| MLLD | `DLLM` | The decode path for depth and visibility and the binding of each output. |
| MASD, MALP | `DSAM`, `PLAM` | Four-channel surface/depth inputs, patch bounds, and where tessellation factors are used. |
| MLVH, MLSI, MLVI, MLLL | `HVLM`, `ISLM`, `IVLM`, `LLLM` | Terrain and skirt vertex ranges, criterion for selecting LOD ranges, and culling inputs. |

Once a candidate path is corroborated, record the exact build hash, the analyst's function label and relevant caller/callee relationship, input field offsets, and the matching stock fixture. Client rendering and parser conclusions remain pending until this evidence and normal in-client captures are available.

## From center checks to surface checks

For an authored cell with verified water triangulation, clip each projected terrain triangle against the active cell and the relevant water triangles. On every clipped polygon the signed height difference between two affine faces has its extrema at the polygon's vertices. Preserve or compare exact crossings at polygon edges and record where the result changes sign. Analyze overlapping authored layers separately until their ownership and draw order are verified. For a native skirt, calculate the finite projected interval and compare the vertical upper and lower profiles against the applicable water over that interval. This distinguishes a contact on the line from a point outside the segment and a vertical intersection from an above-water strip.

These checks can establish geometry for the chosen representation. The Windows stock pass supplies the separate evidence needed for LOD selection, transparent water materials, culling, overlap ownership, and actual rendering behavior. An accepted dry-terrain save exercises preservation of existing water. New liquid authoring requires verification of the regenerated data and its client interpretation. [Native liquid research and acceptance gates](forever-liquid-reference.md#verification-before-native-writes)
