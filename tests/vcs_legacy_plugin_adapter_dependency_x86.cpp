#include <windows.h>
#include <stdint.h>

extern "C" __declspec(dllexport) uint32_t __cdecl
VcsLegacyAdapterDependencyValue() {
    return 0xA1B2C3D4u;
}
