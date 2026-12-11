$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$git = (Get-Command git -CommandType Application | Select-Object -First 1).Path

function Test-DependencyPatchApplied($directory, $patch) {
    # On a clean submodule, git emits stderr and exits nonzero. Windows
    # PowerShell can turn redirected native stderr into a terminating error.
    $ErrorActionPreference = 'Continue'
    $PSNativeCommandUseErrorActionPreference = $false
    & $git -C $directory apply --reverse --check $patch *> $null
    return ($LASTEXITCODE -eq 0)
}

foreach ($entry in @(
    @('src/external/blizzard-archive-library', 'patches/blizzard-archive-local.patch'),
    @('dist/definitions', 'patches/definitions-retail-1215.patch'),
    @('cmake', 'patches/cmake-release.patch'))) {
    $directory = Join-Path $repo $entry[0]
    $patch = Join-Path $repo $entry[1]
    if (Test-DependencyPatchApplied $directory $patch) { continue }
    & $git -C $directory apply --check $patch
    if ($LASTEXITCODE -ne 0) { throw "Dependency patch conflicts: $directory" }
    & $git -C $directory apply $patch
    if ($LASTEXITCODE -ne 0) { throw "Dependency patch failed: $directory" }
}
