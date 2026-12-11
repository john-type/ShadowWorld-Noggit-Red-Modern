# Build Noggit Forever on Windows

This is the Windows configuration that successfully built the Phase 1 editor for WoW Forever **1.60.1.71037**. Use it for a clean Phase 2 build and run the tests below against that build.

| Component | Confirmed configuration |
| --- | --- |
| Visual Studio | Visual Studio 2026 with **Desktop development with C++** |
| CMake generator | `Visual Studio 18 2026` |
| Architecture | `x64` |
| Platform toolset | `-T "v143,version=14.44"` |
| C++ compiler | MSVC `19.44.35230.0` |
| Windows SDK | `10.0.26100.0` |
| Qt | `5.15.2`, MSVC2019 x64, including Widgets, OpenGL, OpenGLExtensions, Network, Xml, Multimedia and Sql |
| CMake | `4.5.1` with `CMAKE_POLICY_VERSION_MINIMUM=3.5` |

Select the 14.44 **v143** x64/x86 build tools and the specified Windows SDK under **Individual components** in Visual Studio Installer. VS 2026 can build with that installed toolset even when its Developer PowerShell defaults to a newer compiler. Git for Windows is needed for the submodules and Python 3 enables the export comparator regression. CMake fetches the remaining source dependencies where no local package is configured. [Visual Studio generator](https://cmake.org/cmake/help/v4.5/generator/Visual%20Studio%2018%202026.html) · [Windows SDK selection](https://cmake.org/cmake/help/v4.5/variable/CMAKE_GENERATOR_PLATFORM.html)

## Get or update the source

Use **Developer PowerShell for VS 2026**. For a new checkout, use a new source directory and clone `forever-editor` directly from the fork.

```powershell
$src = 'C:\WoWModding\Repoz\ShadowWorld-Noggit-Red-Modern'
git clone --branch forever-editor --single-branch --recurse-submodules https://github.com/john-type/ShadowWorld-Noggit-Red-Modern.git $src
Set-Location $src
.\tools\apply-local-dependencies.ps1
```

For an existing checkout, set `$src` to its path and run `Set-Location $src`. Review `git status --short --branch` and retain any work you have in progress. If the checkout already tracks `origin/forever-editor`, run `git pull --ff-only origin forever-editor`. In an existing fork clone that has never checked out that branch, run `git fetch origin forever-editor:refs/remotes/origin/forever-editor` and `git switch --track origin/forever-editor`. Then run `git submodule update --init --recursive` and `.\tools\apply-local-dependencies.ps1`. The script skips already applied patches and stops on an actual conflict. A previously patched submodule can appear modified in Git status.

## Configure, build and run the regressions

Change `$qt` to your actual Qt path. The editor and the standalone regression suite use separate build directories. Use fresh directories after changing the generator, toolset, SDK or Qt installation.

```powershell
cmake --version
$qt = 'C:\Qt\5.15.2\msvc2019_64'
$env:Path = "$qt\bin;$env:Path"
$build = 'build-forever-phase2'
$tests = 'build-forever-phase2-tests'

cmake -S . -B $build -G 'Visual Studio 18 2026' `
  -A 'x64,version=10.0.26100.0' -T 'v143,version=14.44' `
  '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' "-DCMAKE_PREFIX_PATH=$qt"
cmake --build $build --config Release --target noggit --parallel 4

cmake -S tests -B $tests -G 'Visual Studio 18 2026' `
  -A 'x64,version=10.0.26100.0' -T 'v143,version=14.44' `
  '-DCMAKE_POLICY_VERSION_MINIMUM=3.5' "-DCMAKE_PREFIX_PATH=$qt"
cmake --build $tests --config Release --parallel 4
ctest --test-dir $tests -C Release --output-on-failure
```

Check the configure output for Windows SDK `10.0.26100.0` and `The CXX compiler identification is MSVC 19.44.35230.0`. Stop if configuration or compilation fails. If CTest skips an OpenGL test, check the graphics driver and whether the test can create a usable context before counting it as covered. The Release executable and the deployed DLLs and resources are under `build-forever-phase2\bin\Release`.

The regression build also compiles the production export sources with Qt keywords enabled. To run that compile check on its own, use `cmake --build $tests --config Release --target forever_native_export_qt_compile`.

## Stage a separate runtime and project

The original upstream **v1.4.6 Windows x64 release** supplies `definitions-forever` and `listfile.csv`. The commands copy these inputs to a new runtime directory alongside the newly built editor. The original Noggit and game installations serve as read-only inputs. [Upstream v1.4.6 release](https://github.com/Jedert-ShadowWorld/ShadowWorld-Noggit-Red-Modern/releases/tag/v1.4.6)

```powershell
$originalRuntime = 'C:\WoWModding\Toolz\Noggit Red ShadowWorld 1.4.6'
$testRuntime = 'C:\WoWModding\Toolz\Noggit Red Forever Phase 2'
$releaseOutput = Join-Path $src "$build\bin\Release"

if (Test-Path -LiteralPath $testRuntime) { throw 'Choose a new test runtime directory.' }
if (!(Test-Path -LiteralPath (Join-Path $releaseOutput 'noggit.exe'))) { throw 'Build output is missing.' }
New-Item -ItemType Directory -Path $testRuntime -ErrorAction Stop | Out-Null
Copy-Item -Path (Join-Path $releaseOutput '*') -Destination $testRuntime -Recurse -ErrorAction Stop
Copy-Item -LiteralPath (Join-Path $originalRuntime 'definitions-forever') -Destination $testRuntime -Recurse -ErrorAction Stop
Copy-Item -LiteralPath (Join-Path $originalRuntime 'listfile.csv') -Destination $testRuntime -ErrorAction Stop
Set-Location $testRuntime
.\noggit.exe --project-selector --disable-update
```

Keep the complete runtime together and launch it with `$testRuntime` as the working directory. Use a disposable project folder for exports and select your installed 71037 game data as the Forever asset source. Noggit uses per-user Qt settings. Use a separate Windows user profile if you need to isolate existing editor preferences as well as the runtime and project folders.

Run the [ground-effect live checks](forever-phase1.md) and the [Azeroth 31,28 native export checks](forever-azeroth-export-validation.md) with this runtime. Compilation and headless regression tests cover the build and format logic. The interactive editor, Windows graphics driver and the native client's rendering and collision behavior have separate live checks.
