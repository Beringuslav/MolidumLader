# VCS x64 CI validation record

## Successful workflow run

- Repository: `Beringuslav/MolidumLader`
- Branch: `Molidum`
- Workflow: `Build MolidumLader`
- Run: [#12](https://github.com/Beringuslav/MolidumLader/actions/runs/50352687030)
- Tested source commit: `dc83aaed01e477865dc833c56ed5f89cb9162f75`
- Result: **success** (GitHub Actions job and all reported steps completed successfully).

The run compiled the original Mod Loader core in the VCS x64 profile, built the VCS filesystem/data overlay plugin, built the native x64 module plugin and isolated x86 bridge worker, ran the IPC smoke test and the available hook, path, menu, module-validation and overlay tests, verified the package and uploaded the artifacts below.

## Artifacts

| Artifact | Size | SHA-256 |
|---|---:|---|
| `vcs-modloader-x64-package` | 699,570 bytes | `86987f640cde233011c1df23ccb23f3f76d65c5f80ec2d7e9f6754594b8c9753` |
| `std-vcsfs-x64` | 206,312 bytes | `3448a445536850d40a20515580232ca564b323ed7092d3c8f549f4281ccfdc47` |
| `std-vcsasi-x64` | 117,890 bytes | `4e463b5994a6aea3c34c839d9c5d401156f3f81093c347ef60b6248263e4d954` |
| `vcs-x86-bridge-worker` | 62,868 bytes | `2f08a8e7a63d03f26754cae53b6bebb30cbef7d09e907fa438c2836cdc673391` |

Artifact digests are GitHub's SHA-256 values for the uploaded ZIP archives. Artifacts are retained by GitHub until 2027-03-18, subject to repository Actions retention settings.

## What this proves

- The selected original Mod Loader core sources can be prepared and compiled by the VCS x64 build profile.
- The current VCS plugin binaries and separate x86 worker compile.
- The automated IPC, hook, module path, menu layout/backend/redirection, module validation and overlay tests pass in this workflow.
- The workflow can package and upload the expected x64 and x86 components.

## What this does not prove

- It is **not** a live-game test. No GTA Vice City Stories session was launched by this workflow.
- It does not prove that every original Mod Loader plugin or every third-party mod works in VCS x64.
- The x86 worker is an explicit bridge for bridge-aware modules, not transparent in-process execution of arbitrary 32-bit ASI/DLL mods.
- The current `std.vcsfs` overlay/cache implementation is not the original `std.stream` abstract streaming backend. Native CD-directory registration, resource-index mapping, refresh/uninstall behaviour and validated VCS archive directory semantics remain open work.
- The current VCS data merger is not full original `std.data` trait parity.
- Successful compilation does not validate the native menu text-renderer ABI or all in-game menu states.

## Next engineering priorities

1. Validate the package in the actual VCS 20th Anniversary Edition x64 executable and capture startup/module logs.
2. Port the original `std.stream` lifecycle into a VCS-specific backend only after documenting and validating the VCS CD-directory records, archive IDs, model-index table and streaming entry points. Keep the current cache adapter as a separate fallback until native registration is proven.
3. Port the relevant original `std.data` trait mergers one by one, preserving upstream parsers and conflict rules rather than concatenating arbitrary DAT/IDE/IPL text.
4. Continue closing the documented `std.asi` translator gaps and test representative modules individually.
5. Keep the upstream feature parity audit current; do not mark a feature complete from compile success alone.
