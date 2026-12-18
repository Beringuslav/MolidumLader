# Proper Shaders (III/VC) on VCS 20th Anniversary Edition — compatibility test

Status: **not compatible with the current VCS x64 runtime as an ordinary drop-in plugin**.

This document records a controlled test plan. It does not claim that Proper Shaders has been run successfully in VCS.

## What the mod targets

The MixMods release is presented as a graphics mod for the original PC releases of GTA III and GTA Vice City, not as a generic RenderWare shader preset. Its feature description says it replaces the rendering path with a DirectX 11 renderer and includes deferred rendering and AMD FSR 3.2 Frame Generation.

Targeting classic GTA Vice City 1.0 is materially different from targeting GTA Vice City Stories 20th Anniversary Edition x64. Similar game branding or shared engine ancestry does not establish binary, renderer, memory-layout, or asset compatibility.

Authors: Jéssica Natália (author) and Junior_Djjr (co-author). Consult the original MixMods page for the current release and credits.

## What the current VCS-ModLoader log proves

The test log from 2026-12-18 shows:

- `ProperShaders.asi` is discovered by `vcs.std.vcsasi`.
- It is classified as a PE32/x86 module and sent to the separate x86 worker.
- The worker rejects it because it does not export the three VCS-ModLoader bridge entry points, or its bridge initialization fails.
- The same outcome occurs for `Proper Vehicle Damage.asi`.

The x86 bridge is an explicit RPC ABI, not a transparent host for arbitrary legacy ASI plugins. An ordinary VC ASI cannot patch or call into the VCS x64 process through this worker. The current bridge does not expose VCS render-thread callbacks, Direct3D device interfaces, or game-specific rendering functions.

Therefore the current log is **not evidence of a Proper Shaders rendering failure**: the plugin never reaches its normal in-process initialization in VCS.

## Safe, staged test plan

1. Use a separate, clean copy of VCS 20th Anniversary Edition. Do not test in the only playable installation.
2. Keep the existing VCS-ModLoader installation and its known-good package unchanged as the baseline.
3. First test the loader alone and save both `modloader.log` and `modloader-vcs-menu.log`.
4. Add the VC Proper Shaders package only to a separate experimental copy. Do not replace VCS executable files or overwrite VCS renderer/runtime DLLs with files supplied for classic VC.
5. Check the PE architecture of every executable module in the package. Record the architecture and dependencies; do not assume every file is x86.
6. Start the game once and inspect the logs. If the ASI is rejected for missing bridge exports, stop the plugin test there. Do not repeatedly launch a known-incompatible plugin.
7. If the package contains loose shader/config/texture assets, test those separately only after identifying which files are data-only and which are loaded by the VC plugin. Successful Mod Loader file discovery does not mean VCS understands the asset format or uses those assets.
8. Do not enable multiple graphics injectors or shader renderers during this test. Establish a clean baseline before testing any renderer-level integration.

## Compatibility gates before a real port

A real VCS port would require, at minimum:

- a native x64 VCS plugin or a purpose-built VCS x64 adapter;
- verified VCS executable signatures and calling conventions;
- a VCS-specific render lifecycle and Direct3D interface integration;
- explicit handling of the VCS renderer and resource lifecycle;
- independent validation of shader assets and configuration semantics.

A bridge-aware x86 companion could handle isolated tasks through the documented RPC API, but it cannot host the renderer or perform arbitrary VCS process hooks.

## Current conclusion

Proper Shaders is a useful stress-test candidate for the *future* graphics-plugin compatibility layer, but it is not currently a valid pass/fail test of the Mod Loader's ordinary file overlay. The current x86 bridge rejection is expected for a legacy ASI without the bridge ABI. Do not advertise it as supported until a native VCS integration exists and is tested in-game.

## Sources

- MixMods: https://www.mixmods.com.br/2026/10/iii-vc-proper-shaders/
- VCS-ModLoader bridge contract: [VCS_X86_BRIDGE_ABI.md](VCS_X86_BRIDGE_ABI.md)
