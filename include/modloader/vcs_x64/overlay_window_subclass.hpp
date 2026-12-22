#pragma once

#if !defined(_WIN64)
#error The VCS overlay window subclass is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <CommCtrl.h>
#include <cstdint>

#pragma comment(lib, "Comctl32.lib")

#include <modloader/vcs_x64/overlay_runtime.hpp>
#include <modloader/vcs_x64/overlay_input_router.hpp>
#include <modloader/vcs_x64/overlay_window_input.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

// Installs a per-window, chain-safe common-controls subclass. Attach and
// Detach must run on the window's owning thread. The object must outlive the
// subclass; WM_NCDESTROY clears its attachment before the HWND is invalidated.
class WindowInputSubclass {
public:
    WindowInputSubclass(OverlayRegistry& registry, InputRouter& router)
        : registry_(registry), router_(router) {}

    WindowInputSubclass(const WindowInputSubclass&) = delete;
    WindowInputSubclass& operator=(const WindowInputSubclass&) = delete;

    bool Attach(HWND window) {
        if (attached_ || !window || !IsWindow(window)) return false;
        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(window, &process_id);
        if (!thread_id || process_id != GetCurrentProcessId() ||
            thread_id != GetCurrentThreadId())
            return false;

        const UINT_PTR subclass_id =
            static_cast<UINT_PTR>(reinterpret_cast<std::uintptr_t>(this));
        if (!SetWindowSubclass(window, &WindowInputSubclass::SubclassProc,
                subclass_id, reinterpret_cast<DWORD_PTR>(this)))
            return false;

        window_ = window;
        thread_id_ = thread_id;
        subclass_id_ = subclass_id;
        attached_ = true;
        return true;
    }

    bool Detach() {
        if (!attached_) return true;
        if (thread_id_ != GetCurrentThreadId()) return false;
        if (!RemoveWindowSubclass(window_, &WindowInputSubclass::SubclassProc,
                subclass_id_))
            return false;
        registry_.ClearAllInputCapture();
        ClearAttachment();
        return true;
    }

    bool IsAttached() const noexcept { return attached_; }
    HWND Window() const noexcept { return window_; }

private:
    static LRESULT CALLBACK SubclassProc(
        HWND window, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR subclass_id, DWORD_PTR reference_data) {
        auto* self = reinterpret_cast<WindowInputSubclass*>(reference_data);
        if (!self || !self->attached_ || self->window_ != window ||
            self->subclass_id_ != subclass_id)
            return DefSubclassProc(window, message, wparam, lparam);

        if (message == WM_NCDESTROY) {
            self->registry_.ClearAllInputCapture();
            RemoveWindowSubclass(window, &WindowInputSubclass::SubclassProc,
                subclass_id);
            self->ClearAttachment();
            return DefSubclassProc(window, message, wparam, lparam);
        }

        if (message == WM_KILLFOCUS || message == WM_CANCELMODE ||
            message == WM_CAPTURECHANGED ||
            (message == WM_ACTIVATEAPP && wparam == FALSE))
            self->registry_.ClearAllInputCapture();

        InputEvent event{};
        if (!TranslateWindowInputMessage(window, message, wparam, lparam, event) ||
            !self->router_.Route(event))
            return DefSubclassProc(window, message, wparam, lparam);

        // X-button messages require TRUE when consumed; other translated
        // messages use zero. Queue overflow or absent capture always falls
        // through to the next subclass / original game procedure.
        if (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP ||
            message == WM_XBUTTONDBLCLK)
            return TRUE;
        return 0;
    }

    void ClearAttachment() noexcept {
        window_ = nullptr;
        thread_id_ = 0;
        subclass_id_ = 0;
        attached_ = false;
    }

    OverlayRegistry& registry_;
    InputRouter& router_;
    HWND window_ = nullptr;
    DWORD thread_id_ = 0;
    UINT_PTR subclass_id_ = 0;
    bool attached_ = false;
};

}}} // namespace modloader::vcs_x64::overlay
