param(
    [string]$RepositoryRoot = (Join-Path $PSScriptRoot "..")
)
$ErrorActionPreference = "Stop"
$RepositoryRoot = (Resolve-Path $RepositoryRoot).Path
$BuildDirectory = Join-Path $RepositoryRoot "build"
$OutputDirectory = Join-Path $BuildDirectory "vcs-x86-bridge-integration"
$ModuleDirectory = Join-Path $OutputDirectory "modloader\mods\bridge_test"
$GameRootDirectory = Join-Path $OutputDirectory "game-root"

function Assert-X86PeImage([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Required x86 bridge fixture input is missing: $Path"
    }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 0x40 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) {
        throw "Fixture input is not a valid DOS/PE image: $Path"
    }
    $peOffset = [System.BitConverter]::ToInt32($bytes, 0x3C)
    if ($peOffset -lt 0x40 -or $peOffset -gt ($bytes.Length - 6) -or
        $bytes[$peOffset] -ne 0x50 -or $bytes[$peOffset + 1] -ne 0x45 -or
        $bytes[$peOffset + 2] -ne 0 -or $bytes[$peOffset + 3] -ne 0) {
        throw "Fixture input has an invalid PE signature: $Path"
    }
    $machine = [System.BitConverter]::ToUInt16($bytes, $peOffset + 4)
    if ($machine -ne 0x014C) {
        throw ("Fixture input must be x86 PE32 (machine 0x014C): {0} has 0x{1:X4}" -f $Path, $machine)
    }
}
function Write-AsciiFile([string]$Path, [string]$Content) {
    $directory = Split-Path -Parent $Path
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
    [System.IO.File]::WriteAllText($Path, $Content, [System.Text.Encoding]::ASCII)
}

$sampleSource = Join-Path $BuildDirectory "vcs-bridge-sample-x86.dll"
$pathStubsSource = Join-Path $BuildDirectory "vcs-bridge-path-stubs-x86.dll"
$dependencySource = Join-Path $BuildDirectory "vcs-bridge-dependency-x86.dll"
Assert-X86PeImage $sampleSource
Assert-X86PeImage $pathStubsSource
Assert-X86PeImage $dependencySource

if (Test-Path -LiteralPath $OutputDirectory) {
    Remove-Item -LiteralPath $OutputDirectory -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $ModuleDirectory, $GameRootDirectory | Out-Null
Copy-Item -LiteralPath $sampleSource -Destination (Join-Path $ModuleDirectory "bridge_sample_x86.dll")
Copy-Item -LiteralPath $pathStubsSource -Destination (Join-Path $ModuleDirectory "vcs-bridge-path-stubs-x86.dll")
Copy-Item -LiteralPath $dependencySource -Destination (Join-Path $ModuleDirectory "bridge_dependency_x86.dll")

# Module-local files intentionally differ from same-name game-root files.
Write-AsciiFile (Join-Path $ModuleDirectory "bridge_module_probe.txt") "module-local-ok"
Write-AsciiFile (Join-Path $ModuleDirectory "bridge_dependency_probe.txt") "m"
Write-AsciiFile (Join-Path $ModuleDirectory "bridge_cwd_probe\bridge_cwd_probe.txt") "m"
$moduleProfile = "[bridge]" + [char]13 + [char]10 + "path=module-profile" + [char]13 + [char]10
Write-AsciiFile (Join-Path $ModuleDirectory "bridge_profile.ini") $moduleProfile

# Game-root fixtures consumed by read_game_file, VCSFS path resolution, and
# the module-vs-root fallback checks.
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_probe.txt") "bridge-test-ok"
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_resolve_probe.txt") "resolve-path-ok"
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_module_probe.txt") "root-translation-ok"
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_dependency_probe.txt") "r"
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_cwd_probe\bridge_cwd_probe.txt") "r"
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_root_only_cwd\bridge_root_only_probe.txt") "r"
$rootProfile = "[bridge]" + [char]13 + [char]10 + "path=root-profile" + [char]13 + [char]10
Write-AsciiFile (Join-Path $GameRootDirectory "bridge_profile.ini") $rootProfile

$readme = @'
VCS x86 bridge — in-game integration fixture (Stage B7)

This is a bridge-aware x86 test module, not an ordinary legacy ASI.
Install the matching vcs-modloader-x64-package from the same GitHub Actions
run first. It supplies modloader.asi, std.vcsfs.dll, std.vcsasi.dll, and the
x86 worker executable.

1. Close GTA VCS.
2. Merge the fixture's "modloader" directory into the actual game's
   "modloader" directory created from the x64 package's "game-root". The module
   will be installed as:
   modloader\mods\bridge_test\bridge_sample_x86.dll
3. Copy the CONTENTS of this fixture's "game-root" directory directly into
   the actual game installation root (the same directory that contains the
   GTA VCS executable). Do NOT copy the "game-root" folder itself as a nested
   subfolder. The required file must end up at:
   <GTA VCS folder>\\bridge_probe.txt
   and NOT at <GTA VCS folder>\\game-root\\bridge_probe.txt.
   Back up same-name files before replacing them.
4. Start GTA VCS 20th Anniversary Edition x64 and wait for the main menu.
5. Confirm that the dark panel, "Bridge x86 - live overlay" label, and
   textured triangle are visible over the game. The overlay must remain visible
   while the worker is active, and keyboard/mouse controls must still work.
6. Exit the game normally so host-owned overlay cleanup and worker shutdown run.
7. Inspect modloader.log for:
   - "started x86 bridge module:" ending in bridge_sample_x86.dll
   - "bridge ABI sample read game files and accessed the x64 main image"
   - "bridge sample registered a persistent x86 overlay and uploaded an RGBA texture"
   - "x86 bridge shutdown: cleared 1 overlay draw list(s)"
   - "x86 bridge shutdown: released 1 overlay texture(s)"
   - "x86 bridge shutdown: removed 1 owned overlay(s)"
   - "x86 bridge shutdown: complete."

The sample exercises production host services, callbacks, remote IAT hook
notifications, VCSFS path resolution, module-local path translation, CRT and
Win32 APIs, D3DX/D3DCompiler/BASS path stubs, module metadata, bounded
process/main-image memory access, and a persistent bridge-owned overlay. The
visible overlay contains text, a solid panel, and a textured triangle uploaded
as RGBA8 through the x86/x64 bridge. It leaves input capture disabled by default. The host removes the overlay,
draw list and texture automatically when the worker shuts down. The sample loads bridge_dependency_x86.dll
beside itself by default; no environment variable is required for that test.

The sample writes additional bridge_* probe files while running. After saving
the log, remove the dedicated game-root\modloader\mods\bridge_test directory and
the fixture input files copied from "game-root". Also remove generated
bridge_d3dx_save_probe_*.bin and bridge_d3d_write_probe.bin files if present.

If initialization fails or the success log line is absent, do not mark B7
complete. Preserve modloader.log and report the last bridge-related messages.
'@
[System.IO.File]::WriteAllText(
    (Join-Path $OutputDirectory "README.txt"),
    $readme,
    [System.Text.UTF8Encoding]::new($false)
)

$requiredOutputs = @(
    (Join-Path $ModuleDirectory "bridge_sample_x86.dll"),
    (Join-Path $ModuleDirectory "vcs-bridge-path-stubs-x86.dll"),
    (Join-Path $ModuleDirectory "bridge_dependency_x86.dll"),
    (Join-Path $ModuleDirectory "bridge_module_probe.txt"),
    (Join-Path $GameRootDirectory "bridge_probe.txt"),
    (Join-Path $GameRootDirectory "bridge_resolve_probe.txt"),
    (Join-Path $OutputDirectory "README.txt")
)
foreach ($path in $requiredOutputs) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "The in-game bridge fixture is incomplete: $path"
    }
}
Write-Host "Packaged bridge-aware x86 in-game fixture at $OutputDirectory"
