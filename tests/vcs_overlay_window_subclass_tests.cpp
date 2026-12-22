#include <modloader/vcs_x64/overlay_window_subclass.hpp>
#include <cassert>

using namespace modloader::vcs_x64::overlay;

namespace {
int g_forwarded_key_down = 0;

LRESULT CALLBACK GameWindowProc(HWND window, UINT message,
                                WPARAM wparam, LPARAM lparam) {
    if (message == WM_KEYDOWN) ++g_forwarded_key_down;
    return DefWindowProcW(window, message, wparam, lparam);
}
}

int main() {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t* class_name = L"MolidumOverlaySubclassTestWindow";
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &GameWindowProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = class_name;
    assert(RegisterClassW(&window_class) != 0);

    HWND window = CreateWindowExW(0, class_name, L"", WS_OVERLAPPED,
        0, 0, 64, 64, nullptr, nullptr, instance, nullptr);
    assert(window != nullptr);

    OverlayRegistry registry;
    InputEventQueue queue;
    InputRouter router(registry, queue);
    OverlayHandle overlay{};
    assert(registry.Register(1, 1, 10, overlay));
    assert(registry.SetVisible(overlay, true));
    assert(registry.SetInputCapture(overlay, CaptureKeyboard | CaptureMouse));

    WindowInputSubclass input(registry, router);
    assert(input.Attach(window));
    assert(input.IsAttached() && input.Window() == window);

    // Captured messages are queued and do not reach the game's WndProc.
    SendMessageW(window, WM_KEYDOWN, 'A', 1);
    assert(g_forwarded_key_down == 0);
    InputEvent event{};
    assert(router.TryPop(event));
    assert(event.target.token == overlay.token);
    assert(event.type == InputEventType::KeyDown && event.code == 'A');

    // Mouse coordinates remain client-relative and captured input is queued.
    SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(23, 17));
    assert(router.TryPop(event));
    assert(event.type == InputEventType::MouseMove);
    assert(event.x == 23 && event.y == 17);

    // Focus loss releases capture; subsequent input is forwarded unchanged.
    SendMessageW(window, WM_ACTIVATEAPP, FALSE, 0);
    OverlaySnapshot after_focus_loss{};
    assert(registry.GetSnapshot(overlay, after_focus_loss));
    assert(after_focus_loss.input_capture == CaptureNone);
    SendMessageW(window, WM_KEYDOWN, 'B', 1);
    assert(g_forwarded_key_down == 1);

    // Capture cancellation must also release overlay ownership.
    assert(registry.SetInputCapture(overlay, CaptureKeyboard | CaptureMouse));
    SendMessageW(window, WM_CANCELMODE, 0, 0);
    OverlaySnapshot after_cancel{};
    assert(registry.GetSnapshot(overlay, after_cancel));
    assert(after_cancel.input_capture == CaptureNone);
    assert(registry.SetInputCapture(overlay, CaptureKeyboard));
    SendMessageW(window, WM_CAPTURECHANGED, 0, 0);
    OverlaySnapshot after_capture_change{};
    assert(registry.GetSnapshot(overlay, after_capture_change));
    assert(after_capture_change.input_capture == CaptureNone);

    // Explicit detach restores the next procedure in the subclass chain
    // and releases any capture that would otherwise outlive the window hook.
    assert(registry.SetInputCapture(overlay, CaptureKeyboard | CaptureMouse));
    assert(input.Detach());
    assert(!input.IsAttached());
    OverlaySnapshot after_detach{};
    assert(registry.GetSnapshot(overlay, after_detach));
    assert(after_detach.input_capture == CaptureNone);
    SendMessageW(window, WM_KEYDOWN, 'C', 1);
    assert(g_forwarded_key_down == 2);

    // Destroying an attached window must also clear capture and attachment.
    assert(input.Attach(window));
    assert(registry.SetInputCapture(overlay, CaptureKeyboard | CaptureMouse));
    DestroyWindow(window);
    assert(!input.IsAttached());
    OverlaySnapshot after_destroy{};
    assert(registry.GetSnapshot(overlay, after_destroy));
    assert(after_destroy.input_capture == CaptureNone);
    assert(UnregisterClassW(class_name, instance));
    return 0;
}
