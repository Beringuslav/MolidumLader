#pragma once

// Implemented in the temporary upstream core build for the VCS x64 target.
bool InstallVcsBootstrapHooks();

// Restores the native VCS menu table when the original Mod Loader shuts down.
void ShutdownVcsBootstrapHooks();

#include <modloader/vcs_x64/menu_extender_backend.hpp>

// Returns the runtime VCS-native page backend after frontend initialization.
modloader::vcs_x64::menu::MenuExtenderBackend* GetVcsMenuExtenderBackend();
