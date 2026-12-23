#include <modloader/vcs_x64/overlay_window_input.hpp>
#include <cassert>
using namespace modloader::vcs_x64::overlay;
int main() {
    InputEvent event{};
    assert(TranslateWindowInputMessage(nullptr, WM_KEYDOWN, 'A', 1, event));
    assert(event.type == InputEventType::KeyDown && event.code == 'A');
    assert(TranslateWindowInputMessage(nullptr, WM_KEYUP, 'A', 1, event));
    assert(event.type == InputEventType::KeyUp);
    assert(TranslateWindowInputMessage(nullptr, WM_CHAR, 0x20AC, 1, event));
    assert(event.type == InputEventType::Text && event.code == 0x20AC);
    assert(TranslateWindowInputMessage(nullptr, WM_IME_CHAR, 0x3042, 1, event));
    assert(event.type == InputEventType::Text && event.code == 0x3042);
    assert(!TranslateWindowInputMessage(nullptr, WM_UNICHAR, UNICODE_NOCHAR, 0, event));
    const LPARAM pos = MAKELPARAM(320, 240);
    assert(TranslateWindowInputMessage(nullptr, WM_MOUSEMOVE, MK_LBUTTON, pos, event));
    assert(event.type == InputEventType::MouseMove && event.x == 320 && event.y == 240);
    assert(TranslateWindowInputMessage(nullptr, WM_LBUTTONDOWN, MK_SHIFT, pos, event));
    assert(event.type == InputEventType::MouseButtonDown && event.code == 1);
    assert(TranslateWindowInputMessage(nullptr, WM_RBUTTONUP, 0, pos, event));
    assert(event.type == InputEventType::MouseButtonUp && event.code == 2);
    assert(TranslateWindowInputMessage(nullptr, WM_MBUTTONDOWN, 0, pos, event));
    assert(event.code == 3);
    assert(TranslateWindowInputMessage(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), pos, event));
    assert(event.code == 4);
    assert(TranslateWindowInputMessage(nullptr, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), pos, event));
    assert(event.code == 5);
    assert(TranslateWindowInputMessage(nullptr, WM_MOUSEWHEEL, MAKEWPARAM(0, 120), pos, event));
    assert(event.type == InputEventType::MouseWheel && event.value == 120 && event.flags == 0);
    assert(TranslateWindowInputMessage(nullptr, WM_MOUSEHWHEEL, MAKEWPARAM(0, static_cast<WORD>(-120)), pos, event));
    assert(event.flags == 1 && event.value == -120);
    assert(TranslateWindowInputMessage(nullptr, WM_MOUSELEAVE, 0, 0, event));
    assert(event.type == InputEventType::MouseLeave && event.x == -1 && event.y == -1);
    assert(!TranslateWindowInputMessage(nullptr, WM_PAINT, 0, 0, event));
    return 0;
}
