# Noggit Forever compatibility Phase 1

The `forever-editor` branch is based on v1.4.6 at `019a656c7180039ee5235951b8447ed9d2b2b434`. It gives Forever, Shadowlands and Retail the same ground-effect FileDataID resolution in terrain rendering and thumbnails. Wrath uses filename lookup with the existing path and extension normalization.

## Windows build and test runtime

Use the [pinned Windows build guide](forever-windows-build.md) to build the editor and stage a side-by-side runtime with the original Forever definitions and listfile.

## Live acceptance

1. Open the same area that reported the four failures. Enable **Render Detail Doodads** in the Ground Effects Tool. Check the terrain rendering and the thumbnails for the sets used in that area. The exact models are `219108`, `219093`, `219100` and `219019`.
2. Check the new session's log for absence of `world/nodxt/detail/filedataid:` errors for these IDs. If the loader instead reports a normal `.m2` or `.skin` path, record that path and check the copied project's own `listfile.csv`. The upstream release includes all four model paths and their matching skin paths.
3. On test project copies, verify **Save Changed**, **Save Current Tile** and **Save All Tiles**. The ordinary Save Current Tile prompt is expected. The model-loading warning should be absent when all required assets loaded. [Azeroth export validation](forever-azeroth-export-validation.md)
4. Negative control using a fresh disposable project. With Noggit closed, place an empty `world\nodxt\detail\tiftho04.m2` under that project's root only, after confirming that no project file exists at that path. Reopen the affected area, wait for the corrupt override to be logged as a model load error and open Save Changed. Expect **Some models couldn't be loaded**. Cancel the save, then discard the disposable project. The original client and working editor installation are independent of this override.

## Verification scope

The Linux C++ build passed all 17 available regressions. This included the resolver fixture for the four Forever IDs, Shadowlands and Retail numeric routing, Wrath filenames, invalid and overflowing IDs, and the existing load-failure tests. A headless check exercised the existing Forever failure latch with a required model failure and traced the warning guard ahead of all three save modes. The comparison tool was checked against the seven exact-build originals and detected a deliberately removed `MAI2` chunk. The tracked Python test covers identical, changed, missing and malformed synthetic inputs.

Phase 1 was subsequently confirmed working in a live Windows session. The [OpenGL error investigation](forever-opengl-investigation.md) records the repeated rendering messages seen during live testing. Repeat the live ground-effect checks and native export checks with the Phase 2 build.
