#pragma once
#if !defined(_WIN64)
#error The VCS overlay window input adapter is host-side and requires a 64-bit Windows process.
#endif
#include <Windows.h>
#include <cstdint>
#include <modloader/vcs_x64/overlay_input_router.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {
inline std::uint32_t GetOverlayInputModifiers() {
    std::uint32_t modifiers = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) modifiers |= 1u << 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) modifiers |= 1u << 1;
    if (GetKeyState(VK_MENU) & 0x8000) modifiers |= 1u << 2;
    if (GetKeyState(VK_CAPITAL) & 1) modifiers |= 1u << 3;
    return modifiers;
}
inline std::int32_t GetSignedLowWord(LPARAM value) {
    return static_cast<std::int16_t>(LOWORD(static_cast<DWORD_PTR>(value)));
}
inline std::int32_t GetSignedHighWord(LPARAM value) {
    return static_cast<std::int16_t>(HIWORD(static_cast<DWORD_PTR>(value)));
}
inline bool TranslateWindowInputMessage(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam, InputEvent& output) {
    output = {};
    output.modifiers = GetOverlayInputModifiers();
    switch (message) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        output.type = InputEventType::KeyDown;
        output.code = static_cast<std::uint32_t>(wparam);
        output.flags = (static_cast<std::uintptr_t>(lparam) >> 30) & 1u;
        return true;
    case WM_KEYUP: case WM_SYSKEYUP:
        output.type = InputEventType::KeyUp;
        output.code = static_cast<std::uint32_t>(wparam);
        return true;
    case WM_CHAR: case WM_SYSCHAR: case WM_IME_CHAR:
        output.type = InputEventType::Text;
        output.code = static_cast<std::uint32_t>(wparam);
        return true;
    case WM_UNICHAR:
        if (wparam == UNICODE_NOCHAR) return false;
        output.type = InputEventType::Text;
        output.code = static_cast<std::uint32_t>(wparam);
        return true;
    case WM_MOUSEMOVE:
        output.type = InputEventType::MouseMove;
        output.x = GetSignedLowWord(lparam);
        output.y = GetSignedHighWord(lparam);
        output.modifiers |= static_cast<std::uint32_t>(wparam & 0xFFFFu) << 16;
        return true;
    case WM_MOUSELEAVE:
        output.type = InputEventType::MouseLeave;
        output.x = -1;
        output.y = -1;
        return true;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        output.type = InputEventType::MouseButtonDown; output.code = 1; break;
    case WM_LBUTTONUP:
        output.type = InputEventType::MouseButtonUp; output.code = 1; break;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
        output.type = InputEventType::MouseButtonDown; output.code = 2; break;
    case WM_RBUTTONUP:
        output.type = InputEventType::MouseButtonUp; output.code = 2; break;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK:
        output.type = InputEventType::MouseButtonDown; output.code = 3; break;
    case WM_MBUTTONUP:
        output.type = InputEventType::MouseButtonUp; output.code = 3; break;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
        output.type = InputEventType::MouseButtonDown;
        output.code = HIWORD(wparam) == XBUTTON1 ? 4u : 5u; break;
    case WM_XBUTTONUP:
        output.type = InputEventType::MouseButtonUp;
        output.code = HIWORD(wparam) == XBUTTON1 ? 4u : 5u; break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
        output.type = InputEventType::MouseWheel;
        output.value = static_cast<std::int16_t>(HIWORD(wparam));
        POINT point{GetSignedLowWord(lparam), GetSignedHighWord(lparam)};
        if (window) ScreenToClient(window, &point);
        output.x = point.x; output.y = point.y;
        output.flags = message == WM_MOUSEHWHEEL ? 1u : 0u;
        break;
    }
    default: return false;
    }
    if (message != WM_MOUSEMOVE && message != WM_MOUSEWHEEL &&
        message != WM_MOUSEHWHEEL && message != WM_MOUSELEAVE) {
        output.x = GetSignedLowWord(lparam);
        output.y = GetSignedHighWord(lparam);
    }
    output.modifiers |= static_cast<std::uint32_t>(wparam & 0xFFFFu) << 16;
    return true;
}
}}} // namespace modloader::vcs_x64::overlay
