#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <stdint.h>

namespace modloader {
namespace vcs_bridge {

// Read the PE COFF machine field directly. GetBinaryType is intended for
// executable images and is not a reliable DLL architecture detector.
inline WORD ReadPeMachineType(const char* path) {
    if (!path || !*path) return IMAGE_FILE_MACHINE_UNKNOWN;
    HANDLE file = CreateFileA(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return IMAGE_FILE_MACHINE_UNKNOWN;

    WORD machine = IMAGE_FILE_MACHINE_UNKNOWN;
    LARGE_INTEGER fileSize{};
    IMAGE_DOS_HEADER dos{};
    DWORD transferred = 0;
    LARGE_INTEGER zero{};
    if (GetFileSizeEx(file, &fileSize) &&
        fileSize.QuadPart >= static_cast<LONGLONG>(sizeof(dos)) &&
        SetFilePointerEx(file, zero, nullptr, FILE_BEGIN) &&
        ReadFile(file, &dos, static_cast<DWORD>(sizeof(dos)), &transferred, nullptr) &&
        transferred == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= static_cast<LONG>(sizeof(dos))) {
        const uint64_t ntOffset = static_cast<uint32_t>(dos.e_lfanew);
        const uint64_t required = sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
        if (ntOffset <= static_cast<uint64_t>(fileSize.QuadPart) &&
            required <= static_cast<uint64_t>(fileSize.QuadPart) - ntOffset) {
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(ntOffset);
            DWORD signature = 0;
            IMAGE_FILE_HEADER fileHeader{};
            if (SetFilePointerEx(file, position, nullptr, FILE_BEGIN) &&
                ReadFile(file, &signature, sizeof(signature), &transferred, nullptr) &&
                transferred == sizeof(signature) && signature == IMAGE_NT_SIGNATURE &&
                ReadFile(file, &fileHeader, sizeof(fileHeader), &transferred, nullptr) &&
                transferred == sizeof(fileHeader)) {
                machine = fileHeader.Machine;
            }
        }
    }
    CloseHandle(file);
    return machine;
}

} // namespace vcs_bridge
} // namespace modloader
