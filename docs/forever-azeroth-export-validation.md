# Azeroth 31,28 original-versus-save check

Use a disposable Noggit project and an original CASC export from Forever client **1.60.1.71037**. The seven files below cover this comparison. Keep the original exports out of the project so Noggit reads CASC as its source. Record the Noggit build or commit, selected client product/build, and project folder before starting.

## Export the original assets

Use a read-only CASC explorer or your existing exporter against the installed build. Export decompressed files with these names into `C:\NoggitLab\Original`. Export by path where available. If a path is unavailable, check the FileDataID in that build's CASC root before you export and assign the listed filename to the output.

| File under `World\Maps\Azeroth` | Forever 1.60.1.71037 FileDataID |
| --- | ---: |
| `Azeroth.wdt` | 775971 |
| `Azeroth.wdl` | 775970 |
| `Azeroth_31_28.adt` | 777727 |
| `Azeroth_31_28_tex0.adt` | 777730 |
| `Azeroth_31_28_obj0.adt` | 777728 |
| `Azeroth_31_28_obj1.adt` | 777729 |
| `Azeroth_31_28_lod.adt` | 1286973 |

All seven IDs were verified against the build-specific Forever archive. The archived WDT has `MVER`, `MPHD`, `MAIN`, `MAID` and `MAI2`. For 31,28, `MAIN` flags are `0x1` and the async ID is `0`. Its `MAID` row is `777727, 777728, 777729, 777730, 1286973, 1292709, 1292710, 204433`. Compare your own installed CASC exports and stop if one is missing. [Community path mappings](https://github.com/wowdev/wow-listfile/releases/tag/202612101909) · [Exact-build archived WDT](https://forever.rexas.tools/api/file/775971?builds=wowf%401.60.1.71037)

## Run the two no-edit checks

1. In a fresh project open Azeroth at tile **31,28**. Wait for all tile assets to load. Keep optional derived-map generation and MySQL UID persistence off. Leave UID repair unused. Record any missing asset warning and stop the check if one appears.
2. With the tile untouched, press **Ctrl+S** for **Save Changed**. Record which files appeared under the project's `World\Maps\Azeroth` directory. An original WDT copy may appear even with no dirty ADT. This step verifies the ordinary no-edit save path.
3. In a second fresh project open the same tile and repeat the load checks. With the camera inside tile **31,28**, press **Ctrl+Shift+S** for **Save Current**. Accept the standard single-tile warning for this untouched control. Save Current forces the camera's loaded tile through the save path. Keep the project folders separate so the first run cannot supply an override to the second.
4. For each project collect a separate resolved post-save set. Copy all seven originals to a new output folder, then overlay only that run's seven matching project assets. A file absent from the project output still resolves to CASC for an overlay save. Keep the list of actual output overrides alongside the comparison so an inherited file remains distinguishable from an identical generated file.
5. Repeat **Save Changed** after closing and reopening a project that already has a 31,28 ADT override. Capture the resolved bytes both before reopening and after saving, then compare those two sets and their actual override lists. If the first runs produced no ADT override, seed a separate disposable project with a byte-identical 31,28 ROOT export at its canonical path and record that it was seeded for this check. No new terrain edit is needed.

**Save All** (**Ctrl+Shift+A**) attempts to save every loaded tile. If verifying that mode, use a separate disposable project and record all emitted tiles. The seven-file comparator only covers Azeroth 31,28.

Run this example from the repository root in PowerShell with Python 3 installed. Set `$projectMap` to the active project's actual save directory and confirm the save succeeded in `log.txt`. A mistyped directory could report only CASC fallbacks. Use a different `$saved` path for each run.

```powershell
$original = 'C:\NoggitLab\Original'
$projectMap = 'C:\NoggitLab\SaveCurrentProject\World\Maps\Azeroth'
if (!(Test-Path -LiteralPath $projectMap -PathType Container)) { throw 'Check the active project map directory.' }
$saved = New-Item -ItemType Directory -Path 'C:\NoggitLab\ResolvedSaveCurrent'
$names = @(
    'Azeroth.wdt', 'Azeroth.wdl', 'Azeroth_31_28.adt',
    'Azeroth_31_28_tex0.adt', 'Azeroth_31_28_obj0.adt',
    'Azeroth_31_28_obj1.adt', 'Azeroth_31_28_lod.adt'
)
foreach ($name in $names) {
    Copy-Item -LiteralPath (Join-Path $original $name) -Destination $saved.FullName -ErrorAction Stop
    $override = Join-Path $projectMap $name
    if (Test-Path -LiteralPath $override -PathType Leaf) {
        Copy-Item -LiteralPath $override -Destination $saved.FullName -ErrorAction Stop
        Write-Output "Project override: $name"
    } else {
        Write-Output "Original CASC fallback: $name"
    }
}
py -3 .\tools\compare_azeroth_31_28.py $original $saved.FullName
```

The comparator reads only the copies. Exit code `0` means all seven files compared byte-for-byte, `1` means at least one difference needs review, and `2` means a file was missing or a structure could not be checked. With exit code `0`, compare the project override list and save log to confirm which code path you exercised. A sparse output can be valid when Noggit skips byte-identical assets.

## Evaluate the result

| Part | Preservation checks |
| --- | --- |
| WDT | `MPHD` flags, `MAIN` tile existence and index, `MAID` references, the complete `MAI2` chunk, and untouched map-level chunks. |
| WDL | Coarse terrain and holes, global references and offset table. Review any change in the no-edit control. |
| ROOT | Terrain heights and normals, holes, area IDs, vertex colors and shadows, liquid data, sounds, flight bounds and unknown chunks. A header delta can include serializer offsets and needs field-level review. |
| TEX0 | Texture FileDataIDs, layer order and flags, alpha maps, and texture metadata including ground effect references. Differences in alpha encoding require comparison of the decoded samples. |
| OBJ0 | M2 and WMO asset references and UIDs, transforms, scale, placement flags, WMO bounds and doodad sets, and `MCNK` placement references. Review object order if rows were reordered. |
| OBJ1 | Object LOD membership, per-object flags, transforms and metadata, model/WMO extents, doodad sets and cross-reference tables. |
| LOD | Terrain LOD geometry and liquid data. Keep the derived generation run separate if you later need to evaluate these changes. |

The comparator lists changed chunks and counts changed placement rows where their record size is known. Use native client and server checks to establish collision behavior, and keep every unexplained byte difference open before packaging. After both controls, use another clean project for one small stock-texture edit. For geometry and collision, run a separate local height or placement edit and check boundaries, visuals and collision in the test environment.

Forever's existing save workflow can write a WDL even with no dirty ADTs. Its non-Retail WDL writer can change the modern chunk layout, and a dirty map index can rebuild the WDT without `MAID` and `MAI2`. Keep those preservation checks separate from the ground-effect fix. [Save workflow](../src/noggit/MapView.cpp#L4463-L4485) · [WDL writer](../src/noggit/map_horizon.cpp#L420-L427) · [WDT writer](../src/noggit/map_index.cpp#L308-L425)

The exact-build archive contains 256 terrain chunks, 256 texture layer and alpha chunks, and 463 M2 and two WMO placements in each object part. ROOT also contains three `MPTX` chunks and has no top-level `MH2O` or `MFBO`. This specific baseline can check that liquid and flight-bound chunks stay absent. A tile that already contains those chunks is needed to verify preserving their contents. The last three `MAID` references are the two existing map textures and the existing minimap image. Their IDs are in the WDT comparison even though their image data is outside the seven-file scope.
