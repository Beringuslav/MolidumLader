#pragma once

#if !defined(_WIN64)
#error The VCS overlay window subclass is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <CommCtrl.h>
#include <cstdint>

#pragma comment(lib, "Comctl32.lib")

#include <modloader/vcs_x64/engine_dispatcher.hpp>
#include <modloader/vcs_x64/overlay_runtime.hpp>
#include <modloader/vcs_x64/overlay_input_router.hpp>
#include <modloader/vcs_x64/overlay_window_input.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

// Installs a per-window, chain-safe common-controls subclass. If called from
// another thread in this process, Attach schedules the installation through a
// thread-specific WH_GETMESSAGE hook. The object and its module must outlive
// the pending hook and the installed subclass.
class WindowInputSubclass {
public:
    WindowInputSubclass(OverlayRegistry& registry, InputRouter& router,
                        EngineDispatcher* dispatcher = nullptr)
        : registry_(registry), router_(router), dispatcher_(dispatcher) {}

    WindowInputSubclass(const WindowInputSubclass&) = delete;
    WindowInputSubclass& operator=(const WindowInputSubclass&) = delete;

    bool Attach(HWND window) {
        if (!window || !IsWindow(window)) return false;
        const LONG state = InterlockedCompareExchange(&state_, 0, 0);
        if (state == 2 || state == 1)
            return window_ == window;

        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(window, &process_id);
        if (!thread_id || process_id != GetCurrentProcessId())
            return false;
        if (thread_id == GetCurrentThreadId())
            return AttachOnCurrentThread(window, thread_id);

        PendingAttachState& pending = GetPendingAttachState();
        AcquireSRWLockExclusive(&pending.lock);
        if (pending.instance) {
            const bool same_request =
                pending.instance == this && pending.window == window;
            ReleaseSRWLockExclusive(&pending.lock);
            return same_request;
        }

        window_ = window;
        thread_id_ = thread_id;
        subclass_id_ =
            static_cast<UINT_PTR>(reinterpret_cast<std::uintptr_t>(this));
        HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC,
            &WindowInputSubclass::CallWndProcHookProc, nullptr, thread_id);
        if (!hook) {
            ClearAttachment();
            ReleaseSRWLockExclusive(&pending.lock);
            return false;
        }
        pending.instance = this;
        pending.window = window;
        pending.thread_id = thread_id;
        pending.hook = hook;
        InterlockedExchange(&state_, 1);
        ReleaseSRWLockExclusive(&pending.lock);

        // WH_CALLWNDPROC executes on the window thread when this private,
        // benign message is dispatched; subclass installation therefore
        // occurs on the only thread allowed to modify the chain.
        DWORD_PTR message_result = 0;
        if (!SendMessageTimeoutW(window, kAttachMessage, 0, 0,
                SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &message_result)) {
            CancelPendingAttach();
            return false;
        }
        return IsAttached();
    }

    bool Detach() {
        const LONG state = InterlockedCompareExchange(&state_, 0, 0);
        if (state == 0) return true;
        if (state == 1) return CancelPendingAttach();
        if (thread_id_ != GetCurrentThreadId()) return false;
        if (!RemoveWindowSubclass(window_, &WindowInputSubclass::SubclassProc,
                subclass_id_))
            return false;
        registry_.ClearAllInputCapture();
        if (dispatcher_) dispatcher_->ClearWindow(window_);
        ClearAttachment();
        return true;
    }

    bool IsAttached() const noexcept {
        return InterlockedCompareExchange(
            const_cast<volatile LONG*>(&state_), 0, 0) == 2;
    }
    bool IsPending() const noexcept {
        return InterlockedCompareExchange(
            const_cast<volatile LONG*>(&state_), 0, 0) == 1;
    }
    HWND Window() const noexcept { return window_; }

private:
    enum : UINT { kAttachMessage = WM_APP + 0x3A1 };

    struct PendingAttachState {
        SRWLOCK lock = SRWLOCK_INIT;
        WindowInputSubclass* instance = nullptr;
        HWND window = nullptr;
        DWORD thread_id = 0;
        HHOOK hook = nullptr;
    };

    static PendingAttachState& GetPendingAttachState() {
        static PendingAttachState state;
        return state;
    }

    bool AttachOnCurrentThread(HWND window, DWORD thread_id) {
        if (!window || !IsWindow(window) ||
            thread_id != GetCurrentThreadId())
            return false;
        DWORD process_id = 0;
        if (GetWindowThreadProcessId(window, &process_id) != thread_id ||
            process_id != GetCurrentProcessId())
            return false;

        const UINT_PTR subclass_id =
            static_cast<UINT_PTR>(reinterpret_cast<std::uintptr_t>(this));
        if (!SetWindowSubclass(window, &WindowInputSubclass::SubclassProc,
                subclass_id, reinterpret_cast<DWORD_PTR>(this)))
            return false;

        window_ = window;
        thread_id_ = thread_id;
        subclass_id_ = subclass_id;
        InterlockedExchange(&state_, 2);
        return true;
    }

    bool CancelPendingAttach() {
        PendingAttachState& pending = GetPendingAttachState();
        HHOOK hook = nullptr;
        AcquireSRWLockExclusive(&pending.lock);
        if (pending.instance != this) {
            ReleaseSRWLockExclusive(&pending.lock);
            return InterlockedCompareExchange(&state_, 0, 0) != 1;
        }
        hook = pending.hook;
        pending.instance = nullptr;
        pending.window = nullptr;
        pending.thread_id = 0;
        pending.hook = nullptr;
        ClearAttachment();
        ReleaseSRWLockExclusive(&pending.lock);
        if (hook) UnhookWindowsHookEx(hook);
        return true;
    }

    static LRESULT CALLBACK CallWndProcHookProc(
        int code, WPARAM wparam, LPARAM lparam) {
        if (code >= 0 && lparam) {
            const CWPSTRUCT* message = reinterpret_cast<const CWPSTRUCT*>(lparam);
            PendingAttachState& pending = GetPendingAttachState();
            WindowInputSubclass* instance = nullptr;
            HHOOK hook = nullptr;
            DWORD thread_id = 0;
            AcquireSRWLockExclusive(&pending.lock);
            if (pending.instance && pending.window == message->hwnd &&
                pending.thread_id == GetCurrentThreadId() &&
                message->message == kAttachMessage) {
                instance = pending.instance;
                hook = pending.hook;
                thread_id = pending.thread_id;
                pending.instance = nullptr;
                pending.window = nullptr;
                pending.thread_id = 0;
                pending.hook = nullptr;
            }
            ReleaseSRWLockExclusive(&pending.lock);

            if (instance) {
                if (!instance->AttachOnCurrentThread(message->hwnd, thread_id)) {
                    if (instance->dispatcher_)
                        instance->dispatcher_->ClearWindow(message->hwnd);
                    instance->ClearAttachment();
                }
                const LRESULT next = CallNextHookEx(hook, code, wparam, lparam);
                if (hook) UnhookWindowsHookEx(hook);
                return next;
            }
        }
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    static LRESULT CALLBACK SubclassProc(
        HWND window, UINT message, WPARAM wparam, LPARAM lparam,
        UINT_PTR subclass_id, DWORD_PTR reference_data) {
        auto* self = reinterpret_cast<WindowInputSubclass*>(reference_data);
        if (!self || !self->IsAttached() || self->window_ != window ||
            self->subclass_id_ != subclass_id)
            return DefSubclassProc(window, message, wparam, lparam);

        if (message == WM_NCDESTROY) {
            self->router_.RouteFocusEvent(InputEventType::FocusLost);
            self->registry_.ClearAllInputCapture();
            if (self->dispatcher_) self->dispatcher_->ClearWindow(window);
            RemoveWindowSubclass(window, &WindowInputSubclass::SubclassProc,
                subclass_id);
            self->ClearAttachment();
            return DefSubclassProc(window, message, wparam, lparam);
        }

        if (self->dispatcher_) self->dispatcher_->Pump();

        if (message == WM_MOUSEMOVE && window) {
            TRACKMOUSEEVENT tracking{};
            tracking.cbSize = sizeof(tracking);
            tracking.dwFlags = TME_LEAVE;
            tracking.hwndTrack = window;
            tracking.dwHoverTime = HOVER_DEFAULT;
            TrackMouseEvent(&tracking);
        }

        if (message == WM_KILLFOCUS || message == WM_CANCELMODE ||
            (message == WM_ACTIVATEAPP && wparam == FALSE)) {
            self->router_.RouteFocusEvent(InputEventType::FocusLost);
            self->registry_.ClearAllInputCapture();
        } else if (message == WM_SETFOCUS ||
            (message == WM_ACTIVATEAPP && wparam != FALSE)) {
            self->router_.RouteFocusEvent(InputEventType::FocusGained);
        }

        if (message == WM_CAPTURECHANGED) {
            InputEvent mouse_leave{};
            mouse_leave.type = InputEventType::MouseLeave;
            self->router_.Route(mouse_leave);
            self->registry_.ClearInputCaptureFlags(CaptureMouse);
        }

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
        InterlockedExchange(&state_, 0);
    }

    OverlayRegistry& registry_;
    InputRouter& router_;
    EngineDispatcher* dispatcher_ = nullptr;
    HWND window_ = nullptr;
    DWORD thread_id_ = 0;
    UINT_PTR subclass_id_ = 0;
    volatile LONG state_ = 0; // 0=detached, 1=attach pending, 2=attached
};

}}} // namespace modloader::vcs_x64::overlay
