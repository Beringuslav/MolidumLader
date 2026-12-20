#include <modloader/vcs_x64/vcs_plugin_api.hpp>

namespace {
VCSPLUGIN_Context g_observed{};
volatile LONG g_called = 0;
volatile LONG g_init_thread_id = 0;
}

extern "C" __declspec(dllexport) std::uint32_t __cdecl VCSPLUGIN_GetApiVersion() {
    return VCSPLUGIN_API_V3;
}

extern "C" __declspec(dllexport) int __cdecl VCSPLUGIN_Init(
    const VCSPLUGIN_Context* context) {
    if (!context || context->api_version != VCSPLUGIN_API_V3 ||
        context->struct_size != sizeof(VCSPLUGIN_Context) ||
        !context->module || context->base != reinterpret_cast<std::uintptr_t>(context->module) ||
        !context->image_size || !context->binary_hash)
        return 0;
    g_observed = *context;
    InterlockedExchange(&g_init_thread_id, static_cast<LONG>(GetCurrentThreadId()));
    InterlockedExchange(&g_called, 1);
    return 2;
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
