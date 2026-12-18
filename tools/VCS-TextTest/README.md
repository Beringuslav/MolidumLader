# VCS-TextTest

A temporary x64 ASI diagnostic plugin for GTA Vice City Stories 20th Anniversary Edition.

## What it does

- Hooks Direct3D 9 initialization and the device's `Present` method.
- Draws the fixed text **VCS TEXT TEST** in the upper-left corner using a tiny built-in 5x7 bitmap glyph set and Direct3D 9 triangles.
- Writes initialization and hook status to `VCS-TextTest.log` in the game's working directory.
- Has no dependency on Windows fonts, D3DX, or the VCS-ModLoader runtime.

This is deliberately an independent Direct3D overlay test. It verifies that a separately loaded x64 ASI can submit visible text-like geometry in the game frame; it does **not** call or validate VCS's native GXT/font renderer. That distinction lets us isolate the menu text problem without changing the Mod Loader menu or its renderer.

## Build

The GitHub Actions workflow **Build VCS text diagnostic plugin** builds the x64 ASI and publishes the `VCS-TextTest-x64` artifact.

## Install and test

1. Download `VCS-TextTest-x64` from that workflow's successful run.
2. Copy `VCS-TextTest.asi` directly beside `gta_vcs.exe`.
3. Start the game with an x64 ASI loader installed.
4. Check for **VCS TEXT TEST** in the upper-left corner in the main menu and during gameplay.
5. Check `VCS-TextTest.log` in the game working directory if the text does not appear.
6. Remove `VCS-TextTest.asi` after testing.

The plugin is temporary and does not modify game files or Mod Loader configuration.
