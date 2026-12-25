# Original Mod Loader feature parity audit — VCS x64

**Scope:** source-level comparison of the pinned original Mod Loader revision and the VCS 20th Anniversary Edition x64 implementation on branch `Molidum`.

**Pinned upstream revision:** `c44a5bdbf2e56223ca0023f25d4d2d1d996ec9b5`

This document distinguishes source preservation from actual VCS runtime support. A feature is not considered fully ported merely because its original source remains in the repository or because a similarly named file extension is accepted.

## Source preservation

- The original `src/plugins/gta3/` plugin sources are retained unchanged from the pinned upstream revision.
- The original Premake plugin list and `release.lua` are retained. The original plugin projects remain available in the source tree.
- The VCS x64 build is a separate target: `tools/prepare-upstream-x64.ps1` configures and builds the original core for x64 and packages the VCS-specific handlers. It does not build the GTA III/VC/SA plugin DLLs as if they were VCS plugins.
- The VCS runtime handlers are `std.vcsfs.dll` and `std.vcsasi.dll`. They must be assessed against the behaviours of the original plugin set.

## Original plugin mapping

| Original plugin | VCS x64 implementation | Source-level status |
|---|---|---|
| `std.stream` | `std.vcsfs` | Loose DFF/TXD/COL/IFP/ANIM resources, IMG V1 archive overlays, and IMG V2-to-V1 conversion are implemented. The stream classifier does not include `nodes%d.dat`; other unverified streaming behaviours are deliberately not enabled. |
| `std.data` | `std.vcsfs` | VCS DAT overlays, IDE merging, and dedicated merges for carcols, handling, pedstats, surface, ped, pedgrp, weapon, object, particle, procobj, surfaud/surfaceaudio, and surfinfo/surfaceinfo are present. Readme parsing is wired for selected data types. Other original merge behaviours still need a VCS-specific parity review. |
| `std.text` | `std.vcsfs` | GXT overlays and FXT-to-GXT merging are implemented. |
| `std.scm` | `std.vcsfs` | Filename-based `.scm` overrides are present. This is not a CLEO script runtime. |
| `std.movies` | `std.vcsfs` | MPG/Bink filename overlays and a BinkOpen path hook are present. The Bink hook is optional and depends on the target executable exposing the expected import. |
| `std.fx` | `std.vcsfs` | Named overlays for `effects.fxp` and `player.bmp`, plus generic loose-file overlays, are present. |
| `std.bank` | `std.vcsfs` | SFX RAW/SDT and related filename overlays are present. The original `Bank_<X>/sound_<Y>.wav` to SFXPak mapping is not established by the current source audit. |
| `std.dmaudio` | `std.vcsfs` | BASS stream, music, and sample path hooks are present when the target import profile resolves them. Full parity for every original WAV/MP3/ADF path is not yet established. |
| `std.tracks` | `std.vcsfs` | Track and bank lookup filename overlays and BASS path hooks are present. Exact parity with every original streamed-radio behaviour still needs target-backed verification. |
| `std.sprites` | `std.vcsfs` | TXD resources are included in the stream-resource classification and archive/loose-resource overlay paths. |
| `std.asi` | `std.vcsasi` | Native x64 ASI/DLL loading, VCSPLUGIN API handling, dependency path contexts, and bridge-aware x86 modules are implemented. The x86 bridge requires its explicit ABI; arbitrary legacy x86 ASIs are not automatically compatible. |

## Confirmed gaps and conditions

### CLEO scripts are not ported

The original `std.asi` handles CLEO 3/4/5 script extensions such as `.cs`, `.cs3`, `.cs4`, `.cs5`, and `.cm`, in addition to CLEO plugins.

The VCS implementation is different:

- `std.vcsfs` explicitly rejects these script extensions in its behaviour classifier.
- `std.vcsasi` recognizes `.asi`, `.dll`, and `.cleo` module files.
- Recognizing a `.cleo` module does **not** implement the CLEO script runtime or make `.cs`/`.cm` scripts executable.

A compatible VCS x64 CLEO runtime or a deliberate script-runtime port is required before this feature can be marked supported. Merely adding script extensions to a module list would be incorrect.

### Stream-resource game-specific boundaries

The pinned upstream `std.stream` source explicitly gates four resource classes behind `gvm.IsSA()` in `GetResTypeFromExtension`:

- `IPL` as `StreamedScene`;
- `DAT` as `Nodes` (the `nodes%d.dat` resource family);
- `RRR` as `VehRecording`;
- `SCM` as `StreamedScript`.

These are San Andreas streaming behaviours, not universal Mod Loader resource classes. The VCS classifier must not enable them merely because the original enum contains them. In particular, VCS `gta_vcs.dat` is a game data/configuration file handled by the VCS DAT path, not a streamed node file.

Keep the separate mechanisms distinct: the original `std.data` uses an IPL/ZON file overrider to select a matching loose file (its `GetIplFile` helper explicitly does not merge IPL files), and `std.scm` provides filename-based SCM overrides. Excluding IPL/SCM from the IMG stream-resource classifier does not mean those independent paths should be disabled.

The common upstream stream classes are DFF, TXD, COL and IFP. VCS additionally has a standalone `.anim` resource confirmed by GAME.DTZ extraction. The VCS classifier tests explicitly reject SA-only streamed IPL, nodes, RRR and SCM, as well as VCS game DAT files. Any future extension requires evidence of the corresponding VCS x64 engine load path and lifecycle, not just a matching extension.

### Data merge parity

The original `std.data` documentation lists many merge-capable names, but its source registers several of those mergers only for a particular game. The pinned source confirms, for example:

- `ar_stats.dat`, `animgrp.dat`, `melee.dat`, `water.dat`, and `stream.ini` are registered only when `gvm.IsSA()` is true.
- `carmods.dat` is registered only when `gvm.IsSA()` is false (the original III/VC targets).
- `fistfite.dat` is registered only for GTA III or Vice City.

Consequently, the upstream feature table alone is not evidence that these mergers belong in VCS. Some of these filenames are currently recognized by the VCS named-file override index, but override is not merge and recognition does not establish that the VCS executable loads the file or uses the same record schema. The same per-game source-gating check is required for `plants.dat`, `cargrp.dat`, `statdisp.dat`, `shopping.dat`, and other candidates before any VCS port is considered.

For every candidate, first establish that the file exists in the target VCS data set, identify the actual VCS load path and record semantics, and only then decide whether an independent VCS merger is appropriate. Do not copy GTA III/VC/SA merger code or hard-coded reload addresses into VCS merely to match the upstream documentation table.

### Optional audio and movie hooks

BinkOpen and BASS hooks are installed only when the executable profile resolves the relevant imports. CI can compile and test the hook helpers, but it does not prove that every optional import exists or that each audio/movie path works in the live VCS executable.

The pinned upstream audio plugins are also game-gated: `std.dmaudio` installs its SFX/sample path hooks only for GTA III and Vice City; `std.tracks` and `std.bank` initialize only for San Andreas. Their upstream presence therefore does not prove that the same plugin mechanisms are active or appropriate in VCS. The VCS implementation must be justified by VCS executable imports, actual VCS file formats and load paths, rather than by copying the original game's hard-coded hooks. In particular, the `Bank_<X>/sound_<Y>.wav` layout documented by `std.bank` is an SA-specific behaviour until independently confirmed in VCS.

### Automatic refresh and long paths

The VCS x64 watcher must preserve automatic refresh. Runtime log writes are filtered from content notifications, while add/remove/rename events remain visible. Notification paths must not be truncated at `MAX_PATH`, because the x64 file ABI supports longer mod paths.

## Validation boundary

- The VCS x64 CI workflow compiles the original core target, VCS plugins, x86 bridge worker, and the automated protocol/resource/overlay/data tests.
- A successful CI run is build and automated-test evidence; it is not a live-game compatibility result for every feature or third-party mod.
- No GTA III, Vice City, or San Andreas runtime tests are part of this project's current target.
- The VCS in-game validation should be requested only after the integrated package and required feature set are ready.
- The Mod Loader menu remains deferred until the end of the development work.

This audit is a living checklist. Do not mark an original feature as VCS-complete until its VCS implementation and relevant tests or runtime evidence have been reviewed.
