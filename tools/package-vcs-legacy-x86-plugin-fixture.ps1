param(
    [string]$RepositoryRoot = (Join-Path $PSScriptRoot "..")
)
$ErrorActionPreference = "Stop"
$RepositoryRoot = (Resolve-Path $RepositoryRoot).Path
$BuildDirectory = Join-Path $RepositoryRoot "build"
$OutputDirectory = Join-Path $BuildDirectory "vcs-legacy-x86-plugin-integration"
$PluginDirectory = Join-Path $OutputDirectory "modloader\.data\plugins"
$FixtureSource = Join-Path $BuildDirectory "vcs_legacy_plugin_cpp_fixture_x86.dll"
$FixtureDestination = Join-Path $PluginDirectory "legacy_x86_basic_plugin_test.dll"

if (-not (Test-Path -LiteralPath $FixtureSource -PathType Leaf)) {
    throw "The original Mod Loader x86 C++ plugin fixture is missing: $FixtureSource"
}
$bytes = [System.IO.File]::ReadAllBytes($FixtureSource)
if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
    throw "The original Mod Loader plugin fixture is not a valid PE image."
}
$peOffset = [System.BitConverter]::ToInt32($bytes, 0x3C)
if ($peOffset -lt 0x40 -or $peOffset -gt ($bytes.Length - 6) -or
    $bytes[$peOffset] -ne 0x50 -or $bytes[$peOffset + 1] -ne 0x45 -or
    $bytes[$peOffset + 2] -ne 0 -or $bytes[$peOffset + 3] -ne 0) {
    throw "The original Mod Loader plugin fixture has an invalid PE signature."
}
$machine = [System.BitConverter]::ToUInt16($bytes, $peOffset + 4)
if ($machine -ne 0x014C) {
    throw ("The original Mod Loader plugin fixture must be x86 PE32; found machine 0x{0:X4}." -f $machine)
}
if (Test-Path -LiteralPath $OutputDirectory) {
    Remove-Item -LiteralPath $OutputDirectory -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $PluginDirectory | Out-Null
Copy-Item -LiteralPath $FixtureSource -Destination $FixtureDestination

$readme = @'
Original Mod Loader x86 plugin — in-game integration fixture

Install the matching vcs-modloader-x64-package from the same GitHub Actions
run first. It contains the original Mod Loader core and the
vcs-legacy-plugin-worker.exe used to host original 32-bit Mod Loader plugins.

1. Close GTA VCS.
2. Merge this fixture's "modloader" directory into the actual game's
   "modloader" directory. Do not replace the existing .data/plugins folder.
3. Confirm that the fixture DLL ends up at:
   modloader\.data\plugins\legacy_x86_basic_plugin_test.dll
4. Start GTA VCS 20th Anniversary Edition x64 and wait for the main menu.
5. Check modloader.log for both:
   - "legacy C++ basic_plugin startup marker"
   - "Plugin module" loaded through the original x86 plugin API
6. Exit the game normally.
7. Check modloader.log for:
   - "legacy C++ basic_plugin shutdown marker"
   - the original x86 plugin worker shutdown/cleanup messages.
8. Remove only modloader\.data\plugins\legacy_x86_basic_plugin_test.dll.

This fixture uses the original Mod Loader C++ basic_plugin registration and
callback ABI. It is not a VCSML bridge-ABI module and does not replace the
separate bridge-aware x86 integration test. It validates that the packaged
original x86 plugin worker is launched by the original Mod Loader core and
that GetPluginData, metadata initialization, OnStartup and OnShutdown execute.

This fixture does not test arbitrary classic GTA engine addresses, in-process
x86 hooks, RenderWare internals or third-party ASI compatibility. Those
require dedicated VCS x64 semantic adapters and separate target-backed tests.
'@
[System.IO.File]::WriteAllText(
    (Join-Path $OutputDirectory "README.txt"),
    $readme,
    [System.Text.UTF8Encoding]::new($false)
)
if (-not (Test-Path -LiteralPath $FixtureDestination -PathType Leaf) -or
    -not (Test-Path -LiteralPath (Join-Path $OutputDirectory "README.txt") -PathType Leaf)) {
    throw "The original x86 plugin integration fixture package is incomplete."
}
Write-Host "Packaged original Mod Loader x86 plugin fixture at $OutputDirectory"
