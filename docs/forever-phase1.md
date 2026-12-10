# Noggit Forever compatibility Phase 1

The `forever-editor` branch is based on v1.4.6 at `019a656c7180039ee5235951b8447ed9d2b2b434`. It gives Forever, Shadowlands and Retail the same ground-effect FileDataID resolution in terrain rendering and thumbnails. Wrath uses filename lookup with the existing path and extension normalization.

## Windows prerequisites

- Visual Studio 2026 with **Desktop development with C++**, the MSVC x64 compiler and a Windows 10 or 11 SDK.
- CMake **4.2 or newer** for the `Visual Studio 18 2026` generator, Git for Windows, and PowerShell. `cmake --help` should list that generator.
- Qt **5.15** for **MSVC x64**, including Widgets, OpenGLExtensions, Gui, Network, Xml, Multimedia and Sql. `C:\Qt\5.15.2\msvc2019_64` is an example. Use your actual Qt path.
- Access to the pinned Git submodules and CMake source dependencies. The build uses Lua, StormLib, CascLib, JSON, lodepng, Sol2 and FastNoise2. The supplied CMake dependency files handle these when no local package is provided. Windows supplies the OpenGL link library. The editor needs a working OpenGL driver for its visual tests.
- Python 3 for the export comparator and its optional CTest regression.
- The staged `definitions-forever` and bundled listfile from the upstream **v1.4.6 Windows x64 release**. Your existing release installation can supply both. [Pinned build guide](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/blob/019a656c/README.md#L238-L263) · [Release assets and checksums](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/tag/v1.4.6) · [Visual Studio 2026 generator](https://cmake.org/cmake/help/latest/generator/Visual%20Studio%2018%202026.html)

## Clone and build

Use **Developer PowerShell for VS 2026** and clone directly from the fork.

```powershell
$src = 'C:\WoWModding\Repoz\ShadowWorld-Noggit-Red-Modern'
git clone --branch forever-editor --single-branch --recurse-submodules https://github.com/john-type/ShadowWorld-Noggit-Red-Modern.git $src
Set-Location $src
.\tools\apply-local-dependencies.ps1
```

For an existing clone with a clean working tree, use `git fetch origin forever-editor:refs/remotes/origin/forever-editor` followed by `git switch --track origin/forever-editor` the first time. To update an existing `forever-editor` checkout, run `git pull --ff-only origin forever-editor`. After switching or updating, run `git submodule update --init --recursive` and `.\tools\apply-local-dependencies.ps1`. The upstream script applies release compatibility changes locally inside the pinned submodules. Stop on a failed command and check its output before continuing.

```powershell
$qt = 'C:\Qt\5.15.2\msvc2019_64'
$env:Path = "$qt\bin;$env:Path"
$build = 'build-forever-phase1'
$tests = 'build-forever-phase1-tests'

cmake -S . -B $build -G 'Visual Studio 18 2026' -A x64 `
  '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' "-DCMAKE_PREFIX_PATH=$qt"
cmake --build $build --config Release --target noggit --parallel 4

cmake -S tests -B $tests -G 'Visual Studio 18 2026' -A x64 `
  "-DCMAKE_PREFIX_PATH=$qt"
cmake --build $tests --config Release --parallel 4
ctest --test-dir $tests -C Release --output-on-failure
```

Use fresh build directories if changing the generator or Qt location. The executable and CMake deployment output are under `build-forever-phase1\bin\Release`. CMake copies the resources and invokes `windeployqt`. [Upstream runtime rules](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/blob/019a656c/CMakeLists.txt#L419-L471)

## Stage a side-by-side test runtime

The existing installation at `C:\WoWModding\Toolz\Noggit Red ShadowWorld 1.4.6` supplies the two read-only inputs below if it is the upstream v1.4.6 package. You can also extract that original release ZIP to a third directory and use it as `$originalRuntime`.

```powershell
$originalRuntime = 'C:\WoWModding\Toolz\Noggit Red ShadowWorld 1.4.6'
$testRuntime = 'C:\WoWModding\Toolz\Noggit Red Forever Phase 1'
$releaseOutput = Join-Path $src "$build\bin\Release"

if (Test-Path -LiteralPath $testRuntime) { throw 'Choose a new test runtime directory.' }
if (!(Test-Path -LiteralPath (Join-Path $releaseOutput 'noggit.exe'))) { throw 'Build output is missing.' }
New-Item -ItemType Directory -Path $testRuntime | Out-Null
Copy-Item -Path (Join-Path $releaseOutput '*') -Destination $testRuntime -Recurse
Copy-Item -LiteralPath (Join-Path $originalRuntime 'definitions-forever') -Destination $testRuntime -Recurse
Copy-Item -LiteralPath (Join-Path $originalRuntime 'listfile.csv') -Destination $testRuntime
Set-Location $testRuntime
.\noggit.exe --project-selector --disable-update
```

Use the new runtime as the working directory so the Forever profile sees `definitions-forever`. Keep the whole runtime together, including its DLLs, Qt plugin directories, themes, resources and definitions. Noggit uses per-user Qt settings. Run the test under a separate Windows user profile if the existing editor's registry preferences must remain untouched. Set up a new project folder or copy your test project, then point its Forever profile at your existing 71037 game data as the asset source.

## Live acceptance

1. Open the same area that reported the four failures. Enable **Render Detail Doodads** in the Ground Effects Tool. Check the terrain rendering and the thumbnails for the sets used in that area. The exact models are `219108`, `219093`, `219100` and `219019`.
2. Check the new session's log for absence of `world/nodxt/detail/filedataid:` errors for these IDs. If the loader instead reports a normal `.m2` or `.skin` path, record that path and check the copied project's own `listfile.csv`. The upstream release includes all four model paths and their matching skin paths.
3. On test project copies, verify **Save Changed**, **Save Current Tile** and **Save All Tiles**. The ordinary Save Current Tile prompt is expected. The model-loading warning should be absent when all required assets loaded. [Azeroth export validation](forever-azeroth-export-validation.md)
4. Negative control using a fresh disposable project. With Noggit closed, place an empty `world\nodxt\detail\tiftho04.m2` under that project's root only, after confirming that no project file exists at that path. Reopen the affected area, wait for the corrupt override to be logged as a model load error and open Save Changed. Expect **Some models couldn't be loaded**. Cancel the save, then discard the disposable project. The original client and working editor installation are independent of this override.

## Verification scope

The Linux C++ build passed all 17 available regressions. This included the resolver fixture for the four Forever IDs, Shadowlands and Retail numeric routing, Wrath filenames, invalid and overflowing IDs, and the existing load-failure tests. A headless check exercised the existing Forever failure latch with a required model failure and traced the warning guard ahead of all three save modes. The comparison tool was checked against the seven exact-build originals and detected a deliberately removed `MAI2` chunk. The tracked Python test covers identical, changed, missing and malformed synthetic inputs.

Windows compilation, full Qt/OpenGL rendering, live thumbnails, the visible save dialog and native behavior of exported map data require the Windows and game-client checks above.
