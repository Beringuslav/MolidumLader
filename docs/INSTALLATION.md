# Installation guide

This guide is for the experimental **GTA Vice City Stories 20th Anniversary Edition (x64)** build of VCS-ModLoader. It is not for the older, separate `VCSModLoader.dll` / `VCSModLoader32.exe` project.

## 1. Check the game and loader

1. Locate the folder that contains `gta_vcs.exe`. This is the **game root**.
2. Confirm that the game executable is the 64-bit GTA Vice City Stories 20th Anniversary Edition build supported by this project.
3. Install an **x64-compatible Ultimate ASI Loader** (or another compatible x64 ASI loader) for this executable. The loader commonly provides a `dinput8.dll` in the game root. Use the x64 build, not a 32-bit ASI loader.
4. If an ASI loader is already installed, do not overwrite or replace its `dinput8.dll` with a different loader binary.

## 2. Download the VCS-ModLoader package

1. Open the repository's [Actions page](https://github.com/Beringuslav/VCS-ModLoader/actions).
2. Open the latest successful **Compile VCS x64 profile helpers** run on the `main` branch.
3. In the run's **Artifacts** section, download `vcs-modloader-x64-package`.
4. Extract the downloaded archive to a temporary folder.

The package should contain `modloader.asi` and a `modloader` directory. The directory includes the VCS plugins and default configuration templates.

## 3. Copy the files into the game root

Copy the **contents** of the extracted package into the folder containing `gta_vcs.exe`. Merge the `modloader` directory with an existing one if prompted; do not delete existing mod folders or configuration files.

Expected layout:

```text
GTA Vice City Stories/
├── gta_vcs.exe
├── dinput8.dll                 # x64 ASI loader; keep the installed loader
├── modloader.asi               # VCS-ModLoader core
└── modloader/
    ├── .data/
    │   ├── modloader.ini.0
    │   ├── config.ini.0
    │   ├── plugins.ini.0
    │   └── plugins/
    │       └── vcs/
    │           ├── std.vcsfs.dll
    │           ├── std.vcsasi.dll
    │           └── vcs-x86-worker.exe
    └── MyMod/                  # example mod folder; add your mods here
```

If the package's extracted folder contains an additional enclosing directory, open it and copy the actual `modloader.asi` and `modloader` entries—not the enclosing directory itself—into the game root.

## 4. Add a mod

1. Open the game's `modloader` directory.
2. Create one subfolder per mod, for example `modloader\\MyVehicleMod\\`.
3. Copy the mod's files into that folder while preserving their expected relative paths. For example, a mod that contains `models\\gta3.img\\...` should retain that folder structure beneath its own mod folder.
4. Keep Mod Loader's internal `.data` directory for configuration and plugins. Do not place ordinary mod files inside `modloader\\.data\\`.
5. Start the game. The manager discovers mod folders through the original Mod Loader core. Use the in-game **Modloader** entry from the main menu or pause menu to open the manager; both entries use the same manager instance.

To remove a mod, remove its own subfolder from `modloader\\` and allow the loader to refresh, or use the manager's uninstall/disable controls where available. Do not delete the original game files to install or uninstall a replacement.

## 5. Game-root files and priority

Keep the original game files beside `gta_vcs.exe`. The game root is the fallback source for original resources. When a matching resource is provided by an installed mod, the mod overlay is intended to take precedence; if no mod supplies that path, the original game-root resource remains available. Among installed overlays, the manager's priority rules determine the active candidate. The current resource plugin's archive/streaming coverage is still experimental, so this is not a guarantee that every GTA III/VC/SA resource format or mod works in VCS.

Do not copy a mod's files directly over the game's original files. VCS-ModLoader is designed to provide runtime overlays and keep the original files intact.

## 6. First launch and troubleshooting

- Confirm that `modloader.asi` is beside `gta_vcs.exe`, not inside the `modloader` directory.
- Confirm that the ASI loader is 64-bit and loads `modloader.asi`.
- Confirm that both `std.vcsfs.dll` and `std.vcsasi.dll`, plus `vcs-x86-worker.exe`, are under `modloader\\.data\\plugins\\vcs\\`.
- Keep the original `modloader\\.data\\` configuration templates. Do not rename the plugin directory.
- If the game fails to start, temporarily move the newly added `modloader.asi` and `modloader\\.data\\plugins\\vcs\\` directory out of the game root to check whether the issue is related to this experimental build.
- Do not mix files from this package with the older `VCSModLoader.dll` / `VCSModLoader32.exe` implementation.

## Known limitations

This is an experimental integration and has not yet been validated in a live game session. Native x64 ASI/DLL loading, the x86 bridge worker, selected loose-file/IMG V1 overlays, and a limited GTA DAT merge are present, but original `std.asi`, `std.stream`, and `std.data` feature parity is not complete. A 32-bit legacy plugin is **not** automatically compatible merely because the x86 worker is included: it must implement the documented bridge exports and use the bridge ABI, or have a VCS x64 adapter. See [the x86 bridge ABI](VCS_X86_BRIDGE_ABI.md) and [the upstream feature-parity audit](UPSTREAM_FEATURE_PARITY_AUDIT.md).

F1 is not used. Open the manager through **Modloader** in the main menu or pause menu.
