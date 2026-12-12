# Client acceptance for the 31,26 shoreline experiment

This is a Windows test for one isolated Azeroth edit on WoW Forever `wowf` 1.60.1.71037. It requires a native ROOT and terrain LOD candidate that passed the experiment's structural validation, plus a separately verified way to load the set in an isolated client. The offline JSON sidecars provide reference measurements and the stock run can proceed independently. This workspace has the authenticated assets and offline decoders. The authorized client, Ghidra and ReVa were unavailable here. [Native liquid reference](forever-liquid-reference.md#controlled-authored-edit) · [Windows stock rendering and read-only inspection](forever-liquid-client-verification.md)

## Locate the control

Use Azeroth tile **31,26**, half-cell **(29,45)**, which is the center of local liquid cell **(14,22)**. Its Noggit map coordinates are approximately **x 16,593.75, z 13,960.42** yards. Use the original tile in Noggit to identify the location and landmarks, then use normal navigation in the test client. This is an interior ocean cell. The neighboring map tiles are useful controls for continuity.

| Measurement | Authenticated original | Controlled change |
| --- | ---: | ---: |
| ROOT ground at the center | −2.704412 yd | +0.25 yd absolute, a raise of approximately 2.954412 yd |
| Highest surrounding ROOT corner | −0.581871 yd | Unchanged |
| Authored `MH2O` layer | Ocean type `1250`, selector `42`, at 0 yd | Unchanged |
| `MLLD` for the cell | Visible bit `1`, depth byte `5` | Unchanged |
| `MASD` at the cell, distance/direction/depth/surface | `1 / −1.5703125 / 0.58203125 / 0` | Reference candidate `0 / 0 / 0 / 0` |

The expected native data change follows the center across sea level while all four cell corners stay below it. The controlled reference adds one zero-depth shoreline seed, from 252 to 253. The ocean height, mask, `MLLD` coverage of 5,533 cells, local `MH2O` corner depth and attributes, and water patch coverage stay the same. Clipping the four linear ROOT triangles around the raised center against the flat sea plane gives about 0.26 square yards above the plane, roughly 1.5% of the cell. Use a close view because the geometry is small. Whether the player sees the center emerge and how the local foam, transparency or depth shading responds depend on the client. [Original ROOT FileDataID 777717](https://forever.rexas.tools/api/file/777717?builds=wowf%401.60.1.71037) · [Original LOD FileDataID 1286884](https://forever.rexas.tools/api/file/1286884?builds=wowf%401.60.1.71037)

The two coarsest stored LODs keep their stock terrain surface. Levels 2 and 3 reference the raised center after local refinement, and their terrain crosses more of the flat water plane than the fine ROOT patch. Expect the apparent size of the exposed terrain to depend on the active terrain representation. Record unusually broad shoreline changes and compare each transition against the stock run. [Per-LOD geometry and sea-plane measurements](forever-shoreline-experiment.md#root-lod-and-companion-findings)

## Generate and check the lab files

Use the version 1 publication manifest for the exact replacement identities, dependency baseline and rollback requirements. The offline check verifies loose files, and the cold-launch steps verify the client's effective resolution. [CASCEditor publication handoff](forever-shoreline-publication.md)

Prepare original 71037 Azeroth files using the experiment manifest. The lab checks the target and its eight neighbors, the WDT, WDL and occlusion asset, and 31,26's TEX0, OBJ0 and OBJ1. Confirm that the experiment names the stock WDT tile and FileDataIDs. Record the repository commit and keep the authenticated inputs separate from the test client. [Exact input list and SHA-256 values](../tests/fixtures/forever-shoreline-experiment-71037.json) · [Stock asset extraction](forever-azeroth-export-validation.md#export-the-original-assets)

In the pinned Visual Studio Developer PowerShell at the repository root, build the standalone terrain helper. Choose paths for your asset directory and a new output directory. [Windows tools and setup](forever-windows-build.md)

```powershell
cmake -S tests -B C:/NoggitLab/ShorelineTests -G 'Visual Studio 18 2026' `
  -A 'x64,version=10.0.26100.0' -T 'v143,version=14.44' '-DCMAKE_POLICY_VERSION_MINIMUM=3.5'
cmake --build C:/NoggitLab/ShorelineTests --config Release --target forever_shoreline_terrain
python -B tools/probe_forever_shoreline.py --assets C:/NoggitLab/Liquid71037 --terrain-tool C:/NoggitLab/ShorelineTests/Release/forever_shoreline_terrain.exe --output C:/NoggitLab/Shoreline31-26 --emit-experimental
```

Use the helper path printed by your build if the generator places the `.exe` elsewhere. Omitting `--emit-experimental` gives an offline report without native output files. Use a separate new output directory for each run.

1. Open `comparison.json`. Use both `.adt` files only after structural validation succeeds and the receipt confirms their creation. The experiment writes the pair to the lab directory. This records a candidate with `native_exact=false`. Retain the report and record SHA-256 for both emitted assets. A rejected, incomplete or JSON-only run ends at offline inspection.
2. Confirm that the report accounts for the center height, all `MASD` word changes, each of the four terrain LODs, skirts and shared borders. The experimental vote has 45 changed direction words and 40 changed distance words, within the inclusive bounding rectangle `(16,9)` through `(32,24)` of the 132×132 `MASD` raster. The edited center accounts for one depth word. This neighborhood is interior to the tile. Validate the complete output set and preserve unrelated native data. The model agreement supports the bounded experiment, while exact native propagation remains an open question.
3. Verify that your test client already has a supported asset-publication mechanism for this product and build. First prove in the disposable installation that the mechanism can supply and restore a known control pair and can confirm the effective assets after a cold launch. Record the asset IDs and corresponding hashes for the control and candidate. Use its supported rollback procedure and keep the normal play installation separately on its stock profile. The lab emits files for inspection. A separate, verified mechanism is required to load them in the client. [Phase 2 export limits](forever-phase2.md#export-limits)

Record the hashes after the files exist.

```powershell
$shorelineOutput = 'C:\NoggitLab\Shoreline31-26'
Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $shorelineOutput 'azeroth_31_26.adt')
Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $shorelineOutput 'azeroth_31_26_lod.adt')
```

## Capture stock, candidate, and rollback

1. **Stock run.** Launch with the authenticated originals. Record the client build, baseline hashes, resolution, liquid quality, view distance, camera position and direction. Capture the stock target close enough to see the small submerged area. Then move away and reapproach through the same line of sight, allowing the scene to settle between views. Capture a nearby unedited spot outside the candidate's reported changes and a neighboring tile seam as controls.
2. **Candidate run.** Close the client normally, activate the validated asset set in the isolated test profile, and launch a fresh process. Confirm through the verified mechanism that both candidate files are active. Repeat the same close and distant views and the same controls with graphics settings held fixed. Look for the raised center, shading immediately around it, the flat surrounding waterline, and continuity during approach and retreat. Where normal movement allows, compare the same spot from just underwater. Record an unavailable underwater view as pending.
3. **Repeat.** Exit and cold-launch again, confirm the effective asset set, then repeat the close view and one distance transition. Record visible changes and any apparently identical views. Later distance or quality variations are useful separate runs. Camera distance alone identifies a viewing condition. Reporting a specific `MLLL` level requires independent evidence. [General client recording method](forever-liquid-client-verification.md#windows-stock-rendering-pass)
4. **Rollback.** Close the client, restore the complete stock asset set using the publisher's verified rollback workflow, and cold-launch again. Confirm the original asset identities and hashes, then repeat the stock close view, transition and seam control. Retain the stock, candidate and restored captures with the validation report and log. If switching fails, keep the sandbox out of use and restore its recorded stock state before further tests.

### Acceptance

- Both candidate assets and the full intended dependency set were confirmed active after both launches. The controls agree with stock on stable terrain and water coverage. Compare the geometry across frames when waves or lighting vary. The native water outside the edit remains continuous, with no unexplained gap, exposed skirt, missing tile, flicker, culling anomaly or persistent near/distant mismatch.
- The target is consistent with the authored raised center and the unchanged ocean. Candidate screenshots can record an indistinguishable local visual result if the effective files were independently verified. That establishes the absence of an observed regression under those settings. A positive claim about changed foam, water coverage, fog, depth shading or a specific terrain LOD requires separate observations.
- Any crash, missing asset, unverified effective pair, repeatable visual defect, or unsuccessful rollback blocks client acceptance. Stock file checks, sidecars, an editor preview and actual native client rendering are recorded as separate results. Windows client testing for this experiment remains pending.
