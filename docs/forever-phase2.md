# Noggit Forever Phase 2 native map exports

Target client is WoW Forever **1.60.1.71037**. Development starts from Phase 1 commit `4d9ed1e06336f9d38decac613db1d6b46820a9e1`. The supplied comparison ZIP was exported by upstream Noggit Studio v1.4.6 (`019a656c`). Phase 1 was verified separately on Windows. The four repaired ground-effect models loaded with their textures, all three saves worked, the intentional single-tile collision warning still appeared, and the user observed no rendering or performance regressions. Use the [pinned Windows configuration](forever-windows-build.md) for Phase 2. The reported [`GL_INVALID_OPERATION` errors](forever-opengl-investigation.md) have a separate investigation record.

## What Phase 1's comparison found

The original Azeroth 31,28 files came from the exact 71037 build. WDT and terrain LOD were byte-identical in the supplied export. WDL lost 459 `MAOE` records and the original `MLDD`, `MLDX`, `MLMD`, and `MLMX` chunks. It gained 23,552 trailing zero bytes. Its target tile also had 127 changed inner height samples and two changed coarse hole bits. ROOT lost the 13-byte native tail in all 256 `MCNR` chunks, retained stale `MCSE` offsets, changed 22,553 packed normal vectors, rewrote the fourth byte of every color, and altered 115 ground selectors across 87 chunks. TEX0 reordered the texture dictionary and re-encoded alpha while all 676 decoded alpha layers matched. OBJ0 contained a new M2. Its unchanged records included 212 meaningful angle equivalences encoded with a ±360° delta. OBJ1 regenerated 212 stock bounds and the collision-only M2, UID `65746653` and FileDataID `1488891`, lost two chunk references. The ZIP included a placement edit. Its differences therefore cover both an intended change and unrelated serialization changes.

## What Phase 2 writes

| Edit | Output and preservation |
| --- | --- |
| No edit, including reopening or repeating a save | An initial project WDT copy uses the original bytes. No ADT or WDL override is generated for untouched assets. |
| Object addition, movement or deletion | Preserve original placement rows, unsupported native metadata and chunk memberships by UID. Remap references when rows shift, compare rotations modulo 360, and use model collision geometry and valid visual bounds for changed coverage. Update OBJ0 and OBJ1 while preserving ROOT, TEX0, WDT, WDL and terrain LOD. |
| Existing texture painting | Patch the edited TEX0 chunks. Keep original texture slots and metadata, preserve encoded alpha when decoded data is unchanged, and update affected ROOT selector cells where the layer samples change. |
| Ground-effect assignment or exclusion | Update only the relevant layer effect in TEX0 or exclusion stencil in ROOT. Retain encoded alpha and unrelated texture metadata. |
| Supported terrain height edit | Patch affected heights and normals, keep the native normal tails and correct in-file offsets, and retain unrelated ROOT data. Update sampled terrain LOD, the affected WDL tile and the matching conservative occlusion bounds where required. Keep stock WDL records including `MAOE` and native object chunks, and validate `MAOF` offsets and file length. Dry-ground edits on supported liquid tiles preserve the original water chunks and bounds. |
| Vertex color or other supported terrain metadata | Patch the touched ROOT fields. Preserve the fourth vertex-color byte, unrelated chunks and terrain geometry. |

GPU upload work does not count as an edit. **Save Changed** and **Save All** validate and stage the affected files together, including cumulative WDL updates for multiple tiles. Dirty state clears after commit. **Save Current** refuses an edit recorded on multiple tiles and directs the user to a multi-tile save. The existing atomic file writer rolls back already replaced files if a normal commit error occurs. It does not guarantee whole-batch recovery after an abrupt process or OS crash. The original client archives serve as read-only inputs.

## Export limits

- Forever tile topology changes, standalone WDL regeneration, liquid authoring, and geometry operations needing unsupported native LOD regeneration are rejected before changed tile files are committed. This includes changed native hole masks and height edits that would reach the protected liquid footprint or an unverified neighboring liquid border. A missing or unrecognizable LOD, horizon, or required occlusion source also blocks the dependent edit.
- Object edits require supported native OBJ tables, verified asset coverage and compatible object LOD. An add or move that would extend the existing tile-wide object height envelope is refused so object-only saves can keep terrain LOD byte-identical. Cross-tile discovery uses actual coverage plus the native records of loaded and geometrically relevant tiles. This does not establish membership for arbitrarily distant authored references outside those bounds. Work on a clean fixture or a backup when evaluating unusual map assets.
- The writer supports known texture metadata. Adding a FileDataID to a TEX0 with an unsupported parallel table is refused. Output is a project overlay. Client deployment, map data regeneration for ForeverCore, and client reloads are outside this phase.
- If an older export already damaged a project override, keep it as a separate input for comparison. Phase 2 validates the native data needed by each edit. Use a clean project with the matching CASC source for acceptance testing.

## Terrain sculpting on liquid tiles

Windows live testing at `cb747f10` confirmed the Release x64 build, a no-edit save that copied only the WDT, an object-only save that wrote only OBJ0 and OBJ1 on Azeroth 31,27, object persistence after restarting Noggit, and texture painting that wrote ROOT and TEX0. Sculpting 31,27 exposed a guard that treated every height edit on a tile with liquid as a water edit.

The editor now checks the edited ROOT vertices and the affected triangles at all four terrain LOD levels against the verified liquid footprint. The footprint includes authored `MH2O` cells and attributes, `MLLD` coverage, and the native `MALP` patch around PBR water plus a one-cell buffer. A dry edit outside that area can save. The native `MH2O`, `MLLD`, `MASD`, `MALP`, and liquid bounds stay byte-identical, along with TEX0 and both OBJ files for a height-only edit. Border edits also check the existing neighbors' terrain LOD files before staging, including where a locally dry tile borders a wet tile.

Exact 71037 Azeroth 31,27 has 1,372 active PBR lake cells shared by `MH2O` and the `MLLD` visibility mask. `MASD` carries terrain-dependent shoreline and depth samples and has a four-sample overlap with neighboring tiles. The Retail generator writes a different liquid mesh format, explicitly rejects `MASD` and `MALP`, and its depth approximation differs from the original in 680 active cells. A shoreline crossing, a submerged terrain edit, or a coarse terrain triangle that changes over a protected area therefore fails before publication. Some dry cells inside a native patch or near an unverified seam remain guarded. Unrecognized liquid layouts fail closed. [Forever 71037 ROOT](https://forever.rexas.tools/api/file/777722?builds=wowf%401.60.1.71037) · [Forever 71037 LOD](https://forever.rexas.tools/api/file/1286929?builds=wowf%401.60.1.71037) · [Native liquid format reference](https://wowdev.wiki/ADT/v18#MASD_(Forever))

## Automated verification

Run the standalone CMake tests, then point the test suite to locally exported exact assets to enable the additional native cases. Export the originals using the [Azeroth verification guide](forever-azeroth-export-validation.md). Use lowercase filenames for exact fixtures on a case-sensitive filesystem. The optional exact WDT/WDL test can also use `azeroth_occ.wdt`, FileDataID `1101056`, if exported from the same build. The original WDL SHA-256 is `fe7a78146e4d14aa50bce5e154fee592b4c47eba431a8d5f6a5966a24d826f6c` and the original ROOT SHA-256 is `0e7b493ca5e509d61c454793c22bd83241f01862a06ccc3400b4f026d310aca0`.

```powershell
cmake -S tests -B build-forever-phase2-tests '-DNOGGIT_FOREVER_FIXTURE_DIR=C:/NoggitLab/Original'
cmake --build build-forever-phase2-tests --config Release --parallel 4
ctest --test-dir build-forever-phase2-tests -C Release --output-on-failure
```

For the wet-tile tests, also configure `-DNOGGIT_FOREVER_WET_FIXTURE_DIR=C:/NoggitLab/OriginalWet`. Export these original CASC files under lowercase names. The dedicated terrain test needs the ROOT and terrain LOD. The production save regression also uses TEX0, OBJ0 and OBJ1. Client assets are kept outside Git.

| File | 71037 FileDataID |
| --- | --- |
| `azeroth_31_27.adt` | 777722 |
| `azeroth_31_27_tex0.adt` | 777725 |
| `azeroth_31_27_obj0.adt` | 777723 |
| `azeroth_31_27_obj1.adt` | 777724 |
| `azeroth_31_27_lod.adt` | 1286929 |

The wet ROOT SHA-256 is `55ac5d6bc3a84cb2bc47abc2afd753e49b2caeb5bff8d9884ca109509822de0f`. The wet LOD SHA-256 is `9d9ff914a6721a1adc076811448b3d9cb64b7d3be144f23bcf6af34f288064fc`. The tests check a dry sculpt, repeated edits and reopening, rejected shoreline and underwater changes, and preservation after a failed save in a batch. The production save regression uses test doubles for application state and file publication. All **37 CTest tests** passed on Linux with Qt 5.15.2, including OpenGL tests and the original dry and wet assets. All **27 portable tests** passed with the same fixtures. Windows verification of the wet-tile fix and native-client acceptance remain pending.

## Live acceptance

1. Build and stage a separate runtime using the [Windows guide](forever-windows-build.md). Create separate disposable projects for the untouched control and each edit type. Use 71037 as the read-only source and wait for the assets around Azeroth 31,28 to finish loading.
2. In the untouched project, exercise **Save Changed**, **Save Current**, and **Save All**. Accept the existing single-tile collision prompt when appropriate. Resolve each result over the original seven files and require comparator exit `0`. Record actual output filenames. After reopening a project with a valid ADT override, repeat the same save with no new edits. Require identical resolved files and no freshly rewritten WDT or WDL.
3. Add one collision-bearing M2 and one WMO in separate projects. Move and delete an object in additional runs. Require that unchanged stock transforms, flags, bounds and references, including UID `65746653`, survive. In each run only the necessary OBJ files should differ. For an object crossing a tile boundary, capture both tiles. Confirm **Save Current** refuses the multi-tile edit, then confirm **Save Changed** and **Save All** write both sides and that reopening shows one object. Compare both affected tiles' reference sets, then examine culling, collision and line of sight in an independently prepared test environment.
4. Paint a small patch with an existing texture. Measure changed alpha samples and selectors and confirm untouched chunks retain their bytes. In a separate run change a ground effect and paint an exclusion stencil. Confirm the selected ground-effect models still load, the change is local to the expected layer or mask, and the affected area survives reopening.
5. Make a small height-only edit on 31,28. Prefer an interior point, then test a boundary in a separate project. Verify ROOT changes are confined to modified heights and necessary normals, native color/normal metadata is intact, LOD and WDL update only when needed, every WDL pointer remains valid and other tile records remain identical. Keep a deliberately unsupported hole edit in its own disposable project and verify it reports a refusal while the prior project bytes remain intact.
6. On 31,27 make a small inland height edit well away from the lake or the tile border. Verify that the terrain survives reopening, then repeat the save with no new edits. In separate disposable projects, try a shoreline crossing and an underwater height edit. Verify that they report the liquid dependency and leave the previous export unchanged.
7. Record the chosen modes, filenames, comparator exit codes and `log.txt`. Native client rendering and server-side collision require separate verification after authorizing deployment to a test environment. Project export alone verifies the asset structure.
