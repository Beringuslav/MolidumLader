# VCS x86 bridge — B7 in-game integration test

## Purpose and status

B7 validates a bridge-aware 32-bit module and its persistent overlay inside the actual GTA Vice City
Stories 20th Anniversary Edition x64 process. It uses the production original
Mod Loader core, std.vcsfs.dll, std.vcsasi.dll, and the packaged
vcs-x86-worker.exe.

This is not a test of arbitrary legacy GTA III/VC/SA ASI files. A module must
export VCSML_BridgeInitialize, VCSML_BridgeTick, and VCSML_BridgeShutdown,
and must use the bridge host API for cross-bitness services. A normal x86 ASI
that expects its pointers and hooks to exist inside the VCS x64 process remains
unsupported without a dedicated port or adapter.

B6 is complete on workflow #992. B7 remains pending until the in-game test
below is performed and its runtime log is reviewed.

## Fixture artifact

The workflow uploads an artifact named
vcs-x86-bridge-integration-fixture. It contains:

- modloader/mods/bridge_test/bridge_sample_x86.dll — bridge-aware x86 sample;
- modloader/mods/bridge_test/vcs-bridge-path-stubs-x86.dll — test-only x86
  D3DX/D3DCompiler/BASS path API stubs imported by the sample;
- modloader/mods/bridge_test/bridge_dependency_x86.dll — dependency used by the
  sample's LoadLibrary path tests;
- module-local probe files and profile data;
- a game-root/ directory containing corresponding root-level probe files
  used to verify module-local precedence and root fallback;
- README.txt with the copy and cleanup procedure.

The separate vcs-modloader-x64-package artifact from the same workflow run
must be installed first. It contains the original Mod Loader core, the native
VCS plugins, and the x86 worker. Do not mix artifacts from different runs.

## In-game test procedure

1. Close the game.
2. Merge the fixture's modloader directory into the game's existing modloader
   directory.
3. Copy the contents of the fixture's game-root directory into the game
   installation root. Back up same-name files before replacing them.
4. Start GTA VCS 20th Anniversary Edition x64 and wait for the main menu.
5. Confirm that the dark panel, the `Bridge x86 - live overlay` label, and the textured triangle are visibly drawn over the game. Check that keyboard and mouse controls remain usable.
6. Exit normally to exercise host-owned overlay cleanup and worker shutdown.
7. Preserve and inspect modloader.log.

The fixture exercises:

- PE32 x86 detection and bridge-export validation by production std.vcsasi;
- worker launch, v1 handshake, RPC v2 negotiation, and initialization;
- typed semantic services for game/module paths, file access, module metadata,
  and validated memory operations;
- production ReadGameFile callback delivery and nested service calls;
- the supported remote IAT hook notification path;
- module-local precedence, game-root fallback, and path translation for
  Win32, CRT, D3DX, D3DCompiler, and BASS stub imports;
- normal worker tick and shutdown behavior.

The sample now locates bridge_dependency_x86.dll beside itself by default, so
the in-game dependency path checks do not require environment variables. CI
may still override that path to test a separate dependency directory.

While the worker is active, the sample also keeps a visible x86-owned overlay
registered through the production RPC services. It draws a dark panel, a
"Bridge x86 - live overlay" label, and a textured triangle whose 2x2 RGBA8
texture is uploaded in the worker-to-host path. The fixture leaves the overlay at its default no-capture setting, so the game's
keyboard and mouse controls must remain available. The
overlay and texture are removed during normal worker shutdown.

## Acceptance criteria

B7 is not complete merely because the game starts or the worker process is
created. The log must show all of the following:

- started x86 bridge module: with the path ending in bridge_sample_x86.dll;
- bridge ABI sample read game files and accessed the x64 main image;
- bridge sample registered a persistent x86 overlay and uploaded an RGBA texture;
- the visible panel, label and textured triangle are rendered over the game without capturing input;
- x86 bridge shutdown: cleared 1 overlay draw list(s);
- x86 bridge shutdown: released 1 overlay texture(s);
- x86 bridge shutdown: removed 1 owned overlay(s);
- x86 bridge shutdown: complete.
- no bridge initialization, RPC, callback, or hook failure for the sample;
- a normal x86 bridge shutdown: complete. when the game exits.

If any acceptance item is missing, B7 remains open. Keep the complete
modloader.log and report the last bridge-related messages; do not treat a
partial startup message as a pass.

## Cleanup

After capturing the log, remove the dedicated modloader/mods/bridge_test directory,
the fixture input files copied from game-root/, and generated root-level
bridge_d3dx_save_probe_*.bin / bridge_d3d_write_probe.bin files. Do not delete
unrelated user files with similar names.
