param(
    [string]$RepositoryRoot = (Join-Path $PSScriptRoot "..")
)
$ErrorActionPreference = "Stop"
$RepositoryRoot = (Resolve-Path $RepositoryRoot).Path
$BuildDirectory = Join-Path $RepositoryRoot "build"
$OutputDirectory = Join-Path $BuildDirectory "vcs-native-x64-asi-integration"
$ModuleDirectory = Join-Path $OutputDirectory "modloader\mods\native_x64_test"

function Assert-X64PeImage([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Required native x64 fixture input is missing: $Path"
    }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
        throw "Fixture input is not a valid DOS/PE image: $Path"
    }
    $peOffset = [System.BitConverter]::ToInt32($bytes, 0x3C)
    if ($peOffset -lt 0x40 -or $peOffset -gt ($bytes.Length - 0x1A) -or
        $bytes[$peOffset] -ne 0x50 -or $bytes[$peOffset + 1] -ne 0x45 -or
        $bytes[$peOffset + 2] -ne 0 -or $bytes[$peOffset + 3] -ne 0) {
        throw "Fixture input has an invalid PE signature: $Path"
    }
    $machine = [System.BitConverter]::ToUInt16($bytes, $peOffset + 4)
    $optionalMagic = [System.BitConverter]::ToUInt16($bytes, $peOffset + 24)
    if ($machine -ne 0x8664 -or $optionalMagic -ne 0x020B) {
        throw ("Fixture input must be AMD64 PE32+: {0} has machine 0x{1:X4}, optional header 0x{2:X4}" -f $Path, $machine, $optionalMagic)
    }
}

$asiSource = Join-Path $BuildDirectory "vcsasi_native_x64_fixture.asi"
$dependencySource = Join-Path $BuildDirectory "vcsasi_native_x64_dependency_fixture.dll"
Assert-X64PeImage $asiSource
Assert-X64PeImage $dependencySource

if (Test-Path -LiteralPath $OutputDirectory) {
    Remove-Item -LiteralPath $OutputDirectory -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $ModuleDirectory | Out-Null
Copy-Item -LiteralPath $asiSource -Destination (Join-Path $ModuleDirectory "native_x64_test.asi")
Copy-Item -LiteralPath $dependencySource -Destination (Join-Path $ModuleDirectory "vcsasi_native_x64_dependency_fixture.dll")

$readme = @'
Native x64 ASI — in-game integration fixture (Stage C)

Install the matching vcs-modloader-x64-package from the same GitHub Actions
run first. It supplies modloader.asi, std.vcsfs.dll, and std.vcsasi.dll.

1. Close GTA VCS.
2. Merge this fixture's "modloader" directory into the actual game's
   "modloader" directory.
3. Start GTA VCS 20th Anniversary Edition x64 and wait for the main menu.
4. Open modloader\mods\native_x64_test and verify that all six marker files
   listed below were created there:
   - native_x64_parent_dllmain.marker
   - native_x64_parent_dynamic_dllmain.marker
   - native_x64_dependency_dllmain.marker
   - native_x64_dependency_dynamic_dllmain.marker
   - native_x64_dependency_runtime.marker
   - native_x64_dependency_dynamic_runtime.marker
5. Verify that none of those marker files was created in the game root.
6. Check modloader.log for "loaded mod module: native_x64_test.asi".
7. Exit the game normally, then remove the dedicated
   modloader\mods\native_x64_test directory.

The x64 ASI fixture loads a private x64 dependency beside itself. Both modules
perform file operations from DllMain; each also resolves CreateFileA through
GetProcAddress and uses the returned function pointer. The dependency performs
additional direct and dynamic file operations after its DllMain returns.
All markers must remain inside this mod's directory. This checks native x64
ASI loading, dependency resolution, DllMain-time import interception, dynamic
GetProcAddress redirection, and runtime path translation.

This is a test-only fixture. Do not copy its files into the game root and do
not leave the test directory installed after the test.
'@
[System.IO.File]::WriteAllText(
    (Join-Path $OutputDirectory "README.txt"),
    $readme,
    [System.Text.UTF8Encoding]::new($false)
)

$requiredOutputs = @(
    (Join-Path $ModuleDirectory "native_x64_test.asi"),
    (Join-Path $ModuleDirectory "vcsasi_native_x64_dependency_fixture.dll"),
    (Join-Path $OutputDirectory "README.txt")
)
foreach ($path in $requiredOutputs) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "The native x64 ASI fixture is incomplete: $path"
    }
}
Write-Host "Packaged native x64 ASI in-game fixture at $OutputDirectory"
