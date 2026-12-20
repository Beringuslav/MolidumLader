#include <modloader/vcs_x64/vcs_plugin_api.hpp>

namespace {
VCSPLUGIN_Context g_observed{};
volatile LONG g_called = 0;
volatile LONG g_init_thread_id = 0;
}

extern "C" __declspec(dllexport) void __cdecl VCSPLUGIN_Init(
    const VCSPLUGIN_Context* context) {
    if (!context) return;
    g_observed = *context;
    InterlockedExchange(&g_init_thread_id, static_cast<LONG>(GetCurrentThreadId()));
    InterlockedExchange(&g_called, 1);
}

extern "C" __declspec(dllexport) int __cdecl VCSPLUGIN_TestGetState(
    VCSPLUGIN_Context* context) {
    if (!context || !InterlockedCompareExchange(&g_called, 0, 0)) return 0;
    *context = g_observed;
    return 1;
}

extern "C" __declspec(dllexport) DWORD __cdecl VCSPLUGIN_TestGetThreadId() {
    return static_cast<DWORD>(InterlockedCompareExchange(&g_init_thread_id, 0, 0));
}
