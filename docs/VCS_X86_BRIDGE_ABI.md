# VCS-ModLoader x86 bridge ABI

The VCS game process and the original Mod Loader core are AMD64. A 32-bit PE module cannot be loaded into that process. The x86 bridge therefore runs a separate x86 worker process and exposes a small, versioned RPC API to x86 modules that are explicitly built for this bridge.

This is an extension ABI, not a transparent emulator for arbitrary legacy ASI plugins.

## Required exports

An x86 DLL/ASI must export all three C entry points. The worker accepts the undecorated names and MSVC x86's leading-underscore `__cdecl` decoration:

- `VCSML_BridgeInitialize`
- `VCSML_BridgeTick`
- `VCSML_BridgeShutdown`

Include `modloader/vcs_bridge/bridge_protocol.hpp` from this repository. The module must be built for Win32/x86 and use the exact function signatures declared in that header.

The worker probes the three exports without resolving the module or running its normal `DllMain`. A module missing any required export is rejected before normal loading.

## Example

The host API grew by appending optional tail fields while keeping ABI version 1. Check `host->size` before reading optional fields; do not require the newest full structure size if the module only needs the original base services.

```cpp
#include <Windows.h>
#include <stddef.h>
#include <modloader/vcs_bridge/bridge_protocol.hpp>

#define VCSML_HAS_HOST_FIELD(host, field) \
    ((host) && (host)->size >= \
        offsetof(VCSML_BridgeHostAPI, field) + sizeof((host)->field))

static const VCSML_BridgeHostAPI* g_host = nullptr;

extern "C" __declspec(dllexport)
int __cdecl VCSML_BridgeInitialize(const VCSML_BridgeHostAPI* host)
{
    const uint32_t base_size =
        static_cast<uint32_t>(offsetof(VCSML_BridgeHostAPI, get_main_module_info));
    if (!host || host->size < base_size ||
        host->abi_version != VCSML_BRIDGE_ABI_VERSION)
        return 1;

    g_host = host;
    if (g_host->log)
        g_host->log("x86 bridge module initialized");

    if (VCSML_HAS_HOST_FIELD(g_host, get_module_path) &&
        g_host->get_module_path) {
        char module_path[MAX_PATH] = {};
        g_host->get_module_path(module_path, sizeof(module_path));
    }

    return 0;
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeTick(void)
{
    // Called by the x86 worker approximately every 16 ms.
    // Use only the host services declared in the bridge ABI.
}

extern "C" __declspec(dllexport)
void __cdecl VCSML_BridgeShutdown(void)
{
    // Release resources owned by this bridge-aware module.
    g_host = nullptr;
}
```

## Host services in ABI v1

The base fields are `size`, `abi_version`, `log`, `read_game_file`, and `get_game_root`. The following optional services were appended to the ABI v1 structure; check the structure size before using them.

- `get_main_module_info(base_address, image_size)`: returns the VCS main executable image base and image size as 64-bit values.
- `read_main_memory(address, buffer, size)`: reads bytes from the VCS main executable image.
- `write_main_memory(address, buffer, size)`: writes bytes into the VCS main executable image. Writes are limited to 4096 bytes and must stay within one committed image memory region. Page protections are restored and the instruction cache is flushed.
- `get_module_path(buffer, size)`: returns the absolute path of the x86 module loaded in this worker.
- `read_module_file(relative_path, buffer, size)`: reads a file relative to the directory containing that x86 module. Absolute paths and parent-directory traversal are rejected.
- `read_game_file(relative_path, buffer, size)`: reads a game-root-relative file. Path traversal is rejected.

The current IPC message limit is 64 KiB. File and memory reads are bounded by the supplied buffer size and message limit. All calls are synchronous RPC over a private named pipe. Do not retain pointers to temporary buffers passed to a host function. Do not call host functions from `DllMain`.

## Worker process and lifetime

- The x86 worker sets its process working directory to the directory containing the module before loading it. Because the current design runs one module per worker, ordinary relative Win32/CRT file calls from that module resolve from its own directory.
- `VCSML_BridgeTick` is called approximately every 16 ms; it is not a real-time scheduling guarantee.
- When the x64 host stops a worker, it sends the protocol `Shutdown` message. The worker calls `VCSML_BridgeShutdown`, unloads the module, and exits. The host keeps servicing RPC while the shutdown callback runs.
- The module-local host APIs are still useful for explicit, bounded reads; they do not automatically redirect every Win32 or CRT call made by an x86 module.

## What this does and does not bridge

The x86 module runs in a separate 32-bit process. It can execute its own logic and use the declared host services. It cannot directly dereference VCS process addresses, patch VCS memory, install hooks in the VCS process, call arbitrary VCS functions, or use VCS Direct3D interfaces.

Consequently, an existing x86 ASI such as a legacy graphics, shader, widescreen, or physics plugin does not become compatible merely by placing it in a mod folder. Such a plugin needs a bridge-aware x86 port that uses this ABI, or a native x64 VCS adapter for its engine-facing work. The bridge currently exposes no game-function calls, render-thread callbacks, Direct3D interfaces, or engine-specific structures. Those need explicit, versioned x64-side implementations with validated VCS signatures and calling conventions. The memory API is not a substitute for those interfaces.
