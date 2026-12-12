# CASCEditor handoff for the Forever shoreline candidate

The version 1 publication manifest pins the first native wet-terrain client acceptance candidate to **wowf 1.60.1.71037** and Noggit commit **`f4c93e46137195cfa874380c85ad8ee4eb19fc59`**. Its `native_exact` flag is `false`, client acceptance is `pending`, and production liquid writes remain disabled. The Windows-verified dry-terrain baseline is `075765bee5781d468a93370d867930fd7e304c73`. [Publication manifest](forever-shoreline-31-26-publication.json) · [Pinned generation procedure](forever-shoreline-experiment.md) · [Comparison receipt](forever-shoreline-31-26-comparison.json)

## Input contract

| Role | FileDataID | Local payload basename | Original CASC content key | Candidate CASC content key |
| --- | ---: | --- | --- | --- |
| ROOT | 777717 | `azeroth_31_26.adt` | `bcfae50911eb3b2a2a9e370ab6ab194f` | `7169f541b23fe8c6112c96b1275d4310` |
| LOD | 1286884 | `azeroth_31_26_lod.adt` | `bd8c7832e35d5b058b3272d430c986fb` | `1851ea673df7d6a643dffd607eb41774` |

Consumers select the schema by `format` and `formatVersion`. Each replacement has an `original` identity relative to the stock directory and a `modified` identity relative to the candidate directory. The `bundleLayout` fields name those directories in the local preservation archive. Resolve by `fileDataID`; `logicalPath` supplies the known logical name for diagnostics. The 22 dependencies are verify-only controls. They include WDT, WDL, occlusion, the target texture and object splits, and the eight neighboring ROOT/LOD pairs. Each carries its own expected FileDataID, decoded length, content key and SHA-256. The two sets account for all 24 authenticated stock assets. [Source fixture manifest](../tests/fixtures/forever-shoreline-experiment-71037.json)

`size`, `cascContentKey` and `sha256` describe **decoded** payloads. The content key is the MD5 of those bytes. An encoding key comes from the publisher's actual encoding and must be recorded from the effective resolver. `sha256Utf8Lf` is for the two JSON provenance files only. It hashes their UTF-8 text bytes after CRLF-to-LF normalization. Asset checks always hash the exact raw bytes.

Run the offline verifier from the repository root. Pass the preserved stock and candidate directories or equivalent authenticated extractions. Keep `comparison.json` with the two candidate ADTs. The verifier compares the plan to the pinned fixture and receipt, checks both split identities and verifies the preservation controls. It has no publishing or client operations.

```powershell
python -B tools/verify_forever_shoreline_publication.py `
  --stock C:/NoggitLab/Shoreline71037/stock `
  --candidate C:/NoggitLab/Shoreline71037/candidate
```

## Activation and rollback contract

1. Establish the effective stock view from a fresh client process in the isolated development profile. Bind the active product and version explicitly. Record the build/configuration keys, resolver locale and content context, and the executable and process identity. Resolve both IDs and all 22 control IDs in that view. A staged-file hash or a content-index entry alone establishes only the identity of the staged bytes.
2. Stop the client. Capture a durable mutation inventory before the first change. Include the effective build and configuration pointers, content and resolution mappings, overlay and search order, and any local data, index or cache the publisher will change. Store each original's bytes and metadata or record its prior absence. Keep the original archive read-only. A previous incomplete transaction must be reconciled before a new attempt.
3. Activate both replacements together in the test profile. A failed or interrupted activation or unverified effective readback triggers restoration of the journaled state. On a fresh candidate launch verify the full FileDataID-to-decoded-payload resolution for both replacements and the unchanged control set. Record resolution path and encoding key where applicable. Then capture the terrain, water, distance transitions and seam controls in the client.
4. Stop the client and restore the original build/configuration and resolution order after any test run, including an unsuccessful or aborted run. Restore all preimages and remove candidate-owned state created by the transaction. On a fresh rollback launch verify the original pair, unchanged dependency identities, and absence of active candidate resolution. Reconcile the mutation inventory before releasing the captured preimages. A comparison of the loose ADTs alone is insufficient rollback evidence. [Exact client acceptance sequence](forever-shoreline-client-acceptance.md)

This is a data handoff for the standalone CASCEditor effort. It leaves the backend's reversible staging and activation mechanism to that project, where `cascette-rs` remains the primary candidate. The manifest records the evidence that a future publisher needs to produce. It does not record a successful activation, cold launch, rendering pass or rollback.

## Offline research follow-up

### MASD selection

On the preserved 31,26 case, the strongest tested 45-label model disagreed with the stock labels at one sample within a Chebyshev radius of 16 around `(16,24)`. The strongest 43-label alternative disagreed at seven. The first model reproduced 22 of 23 archived occurrences of the two competing tie patterns. One archived occurrence favored the alternative. The 45-label model uses synchronous full-neighbor strides `128,64,32,16,8,4,2,1`, followed by a horizontal stride-2 pass. It ranks exact squared distances, then the seed's x and y coordinates. The 43-label model uses two synchronous full stride-1 passes before `128,64,32,16,8,4,2,1`, and keeps the first equally near source in center-then-raster stencil order. Both skip samples outside the window. This supports the pinned candidate for an experiment while leaving the native rule unresolved.

A second, independent probe starts from the **stock** tile and raises half-cell `(33,49)` to `0.25` yards. The nine selected models agree on 31 changed labels. The 43-family alternative predicts 40, with the differences confined to nine direction words. At MASD raster `(19,22)`, the selected models preserve `0xbd4e` and the alternative predicts `0xb3d7` with the same distance. Use these raw words to distinguish native generation if an independently regenerated pair becomes available. The probe has no native output and is separate from client acceptance of the preserved candidate. [Existing authored-input tooling](forever-liquid-reference.md#controlled-authored-edit) · [Propagation implementation](../tools/forever_liquid_reference/shoreline.py)

### MALP subdivision

Every measured interior edge coordinate in the discovery and held-out sets, 580 and 815 respectively, occurs on an authored source boundary for the same liquid identity somewhere in its tile. But 136 and 162 edges respectively cut entirely through same-identity active contacts. This rules out making subdivision decisions solely from locally visible source boundaries. Most of those cuts also have continuous authored water height and depth. Many coarse rectangles start off their own inferred power-of-two grid, ruling out another simple alignment constraint. The evidence supports using the global set of same-identity source coordinates to narrow a future partition search.

Authenticated Forever builds 1.60.1.69876 and 1.60.1.71037 supply native before/after controls. At 33,49, seven active mask cells changed with no terrain edits. The two MALP rectangles keep their geometry, order and tessellation, with updated lake-height bounds. Adjacent 34,49 keeps its active mask as well and changes the lake bounds. At 34,51 and 35,51, 131 and 39 authored water cells were added, respectively. The native files add a river patch on each tile with matching factors across the shared water contact along rows 24–30. Terrain also changed in that pair. These archives provide distinct controls for bounds updates and cross-seam insertion. The general non-slicing subdivision rule remains open. [Original subdivision and tessellation evidence](forever-liquid-reference.md#malp-subdivision-and-edge-factors)
