#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

extern "C" __declspec(dllimport)
BOOL WINAPI VcsasiWriteRuntimeMarker(void);

extern "C" __declspec(dllexport)
BOOL WINAPI VcsasiParentProbe(void) {
    return VcsasiWriteRuntimeMarker();
}
