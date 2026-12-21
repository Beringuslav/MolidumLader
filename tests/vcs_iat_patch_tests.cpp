#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <modloader/vcs_bridge/iat_patch.hpp>
#include <iostream>
#include <cstring>
#include <stdexcept>

namespace {
HANDLE WINAPI TestCreateFileA(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                              DWORD, DWORD, HANDLE) {
    return INVALID_HANDLE_VALUE;
}
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}


void TestPatchRecordReservation() {
    std::vector<vcsml_iat::Patch> patches;
    Require(vcsml_iat::ReservePatchRecord(patches),
        "Could not reserve the first IAT patch record.");
    Require(patches.capacity() >= 1 && patches.empty(),
        "IAT patch record reservation changed entries or failed to reserve capacity.");
    patches.push_back(vcsml_iat::Patch{});
    const std::size_t old_capacity = patches.capacity();
    Require(vcsml_iat::ReservePatchRecord(patches),
        "Could not reserve capacity for a subsequent IAT patch record.");
    Require(patches.capacity() >= 2 && patches.size() == 1 &&
            patches.capacity() >= old_capacity,
        "Subsequent IAT patch reservation corrupted existing records.");
}

void TestModuleScopedRestore() {
    auto* slots = static_cast<ULONG_PTR*>(VirtualAlloc(
        nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Require(slots != nullptr, "Could not allocate module-scoped IAT test slots.");
    try {
        HMODULE first_module =
            reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x1000));
        HMODULE second_module =
            reinterpret_cast<HMODULE>(static_cast<std::uintptr_t>(0x2000));
        slots[0] = 0x2222;
        slots[1] = 0x4444;
        std::vector<vcsml_iat::Patch> patches;
        patches.push_back(vcsml_iat::Patch{
            first_module, &slots[0], 0x1111, 0x2222, "CreateFileA"});
        patches.push_back(vcsml_iat::Patch{
            second_module, &slots[1], 0x3333, 0x4444, "CreateFileA"});

        vcsml_iat::RestoreModule(first_module, patches);
        Require(slots[0] == 0x1111,
            "Restoring one module did not restore its own IAT slot.");
        Require(slots[1] == 0x4444,
            "Restoring one module incorrectly changed another module's IAT slot.");
        Require(patches.size() == 1 && patches[0].module == second_module,
            "Module-scoped restoration removed another module's patch records.");

        vcsml_iat::RestoreModule(second_module, patches);
        Require(slots[1] == 0x3333 && patches.empty(),
            "The remaining module's IAT patch was not restored independently.");
    } catch (...) {
        VirtualFree(slots, 0, MEM_RELEASE);
        throw;
    }
    VirtualFree(slots, 0, MEM_RELEASE);
}

void TestBoundImportWithoutOriginalThunk() {
    constexpr std::size_t image_size = 0x2000;
    auto* image = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, image_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Require(image != nullptr, "Could not allocate synthetic PE image.");

    auto cleanup = [&]() { VirtualFree(image, 0, MEM_RELEASE); };
    try {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;

        auto* nt = reinterpret_cast<vcsml_iat::NativeNtHeaders*>(image + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.Machine = vcsml_iat::NativeMachine;
        nt->OptionalHeader.Magic = vcsml_iat::NativeOptionalHeaderMagic;
        nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image_size);
        nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress = 0x300;
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size =
            2 * sizeof(IMAGE_IMPORT_DESCRIPTOR);

        auto* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(image + 0x300);
        descriptor[0].Name = 0x500;
        descriptor[0].FirstThunk = 0x600;
        descriptor[0].OriginalFirstThunk = 0; // Simulate a bound import with no ILT.
        std::memcpy(image + 0x500, "KERNEL32.dll", sizeof("KERNEL32.dll"));

        HMODULE kernel32 = GetModuleHandleA("KERNEL32.dll");
        Require(kernel32 != nullptr, "Could not locate KERNEL32.dll.");
        const auto original = reinterpret_cast<ULONG_PTR>(
            GetProcAddress(kernel32, "CreateFileA"));
        Require(original != 0, "Could not resolve CreateFileA.");

        auto* iat = reinterpret_cast<vcsml_iat::NativeThunkData*>(image + 0x600);
        iat[0].u1.Function = original;
        iat[1].u1.Function = 0;

        std::vector<vcsml_iat::Patch> patches;
        Require(vcsml_iat::Apply(reinterpret_cast<HMODULE>(image),
            "KERNEL32.dll", "CreateFileA",
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA), patches),
            "Bound-import IAT traversal or patch operation failed.");
        Require(patches.size() == 1,
            "Expected the bound import without OriginalFirstThunk to be patched.");
        Require(iat[0].u1.Function ==
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA),
            "Bound import slot does not contain replacement.");

        vcsml_iat::Restore(patches);
        Require(iat[0].u1.Function == original,
            "Bound import slot was not restored.");

        Require(vcsml_iat::ApplyAnyLibrary(reinterpret_cast<HMODULE>(image),
            "CreateFileA", reinterpret_cast<ULONG_PTR>(&TestCreateFileA), patches),
            "Wildcard-library IAT patch operation failed.");
        Require(patches.size() == 1 && patches[0].symbol &&
            std::strcmp(patches[0].symbol, "CreateFileA") == 0,
            "Wildcard-library patch did not retain the imported symbol.");
        Require(iat[0].u1.Function ==
            reinterpret_cast<ULONG_PTR>(&TestCreateFileA),
            "Wildcard-library import slot does not contain replacement.");
        vcsml_iat::Restore(patches);
        Require(iat[0].u1.Function == original,
            "Wildcard-library import slot was not restored.");
    } catch (...) {
        cleanup();
        throw;
    }
    cleanup();
}
}

int main() {
    try {
        TestBoundImportWithoutOriginalThunk();
        TestPatchRecordReservation();
        TestModuleScopedRestore();

        std::cout << "VCS x64 IAT patch tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "VCS x64 IAT patch tests failed: " << error.what() << "\n";
        return 1;
    }
}
