#include <modloader/vcs_x64/overlay_runtime.hpp>
#include <cassert>
#include <cstdint>
#include <vector>

using namespace modloader::vcs_x64::overlay;

int main() {
    OverlayRegistry registry;
    OverlayHandle first{}, second{}, third{}, target{}, invalid{};
    assert(!registry.Register(0, 1, 0, invalid));
    assert(!registry.Register(1, 0, 0, invalid));
    assert(registry.Size() == 0);

    assert(registry.Register(10, 1, 5, first));
    assert(registry.Register(10, 1, 5, second));
    assert(registry.Register(20, 3, 10, third));
    assert(first.IsValid() && second.IsValid() && third.IsValid());
    assert(first.token != second.token && registry.Size() == 3);

    assert(!registry.SetInputCapture(first, CaptureKeyboard));
    assert(registry.SetVisible(first, true));
    assert(registry.SetVisible(second, true));
    assert(registry.SetVisible(third, true));
    assert(!registry.SetInputCapture(first, 0x80000000u));
    assert(registry.SetInputCapture(first, CaptureKeyboard));
    assert(registry.SetInputCapture(second, CaptureKeyboard | CaptureMouse));
    assert(registry.SetInputCapture(third, CaptureMouse | CaptureText));

    assert(registry.FindInputTarget(CaptureKeyboard, target));
    assert(target.token == second.token);
    assert(registry.FindInputTarget(CaptureMouse, target));
    assert(target.token == third.token);
    assert(registry.FindInputTarget(CaptureText, target));
    assert(target.token == third.token);
    assert(!registry.FindInputTarget(CaptureKeyboard | CaptureMouse, target));
    assert(!registry.FindInputTarget(0x80000000u, target));

    // Hiding the top overlay releases its capture and reveals the next owner.
    assert(registry.SetVisible(third, false));
    assert(registry.FindInputTarget(CaptureMouse, target));
    assert(target.token == second.token);
    assert(registry.SetInputCapture(second, CaptureKeyboard));
    assert(registry.SetInputCapture(first, CaptureMouse));
    assert(registry.FindInputTarget(CaptureMouse, target));
    assert(target.token == first.token);

    std::vector<OverlaySnapshot> snapshot;
    assert(registry.SnapshotVisible(snapshot));
    assert(snapshot.size() == 2);
    assert(snapshot[0].z_order == 5 && snapshot[0].handle.token == first.token);
    assert(snapshot[1].z_order == 5 && snapshot[1].handle.token == second.token);
    OverlaySnapshot fixed_snapshot[kMaxRegisteredOverlays]{};
    const std::size_t fixed_count =
        registry.CopyVisibleSnapshots(fixed_snapshot, kMaxRegisteredOverlays);
    assert(fixed_count == 2);
    assert(fixed_snapshot[0].handle.token == first.token);
    assert(fixed_snapshot[1].handle.token == second.token);

    assert(registry.Unregister(first));
    assert(!registry.SetVisible(first, false));
    assert(!registry.SetInputCapture(first, CaptureNone));
    assert(!registry.Unregister(first));

    OverlayHandle replacement{};
    assert(registry.Register(10, 2, 20, replacement));
    assert(replacement.token != first.token);
    assert(registry.SetVisible(replacement, true));
    assert(registry.SetInputCapture(replacement, CaptureKeyboard));
    assert(registry.FindInputTarget(CaptureKeyboard, target));
    assert(target.token == replacement.token);

    // Window deactivation/focus loss releases every overlay's capture,
    // without changing visibility or ownership.
    assert(registry.SetInputCapture(second, CaptureKeyboard | CaptureText));
    assert(registry.SetInputCapture(replacement, CaptureMouse));
    assert(registry.ClearAllInputCapture() == 2);
    assert(registry.Size() == 3);
    assert(registry.FindInputTarget(CaptureKeyboard, target) == false);
    assert(registry.FindInputTarget(CaptureMouse, target) == false);
    assert(registry.SetInputCapture(second, CaptureKeyboard));
    // The replacement belongs to generation 2 and must retain its own
    // capture when generation 1 is torn down below.
    assert(registry.SetInputCapture(replacement, CaptureKeyboard));

    // Module teardown is scoped to the exact module generation.
    assert(registry.UnregisterOwner(10, 1) == 1);
    assert(registry.Size() == 2);
    assert(registry.FindInputTarget(CaptureKeyboard, target));
    assert(target.token == replacement.token);
    assert(registry.UnregisterOwner(10, 2) == 1);
    assert(registry.Size() == 1);
    assert(registry.UnregisterOwner(20, 3) == 1);
    assert(registry.Size() == 0);
    assert(!registry.FindInputTarget(CaptureKeyboard, target));

    // Registration is bounded and uses the same capacity as draw-list storage.
    OverlayRegistry bounded_registry;
    OverlayHandle bounded[kMaxRegisteredOverlays]{};
    for (std::size_t i = 0; i < kMaxRegisteredOverlays; ++i) {
        assert(bounded_registry.Register(1000 + i, 1,
            static_cast<std::int32_t>(i), bounded[i]));
    }
    assert(bounded_registry.Size() == kMaxRegisteredOverlays);
    OverlayHandle overflow{};
    assert(!bounded_registry.Register(9999, 1, 9999, overflow));
    assert(!overflow.IsValid());
    std::vector<OverlaySnapshot> bounded_snapshot;
    for (const OverlayHandle& handle : bounded)
        assert(bounded_registry.SetVisible(handle, true));
    assert(bounded_registry.SnapshotVisible(bounded_snapshot));
    assert(bounded_snapshot.size() == kMaxRegisteredOverlays);
    OverlaySnapshot single_snapshot[1]{};
    assert(bounded_registry.CopyVisibleSnapshots(single_snapshot, 1) ==
        kMaxRegisteredOverlays);
    assert(single_snapshot[0].handle.token == bounded[0].token);
    assert(bounded_registry.CopyVisibleSnapshots(nullptr, 0) ==
        kMaxRegisteredOverlays);
    for (const OverlayHandle& handle : bounded)
        assert(bounded_registry.Unregister(handle));
    assert(bounded_registry.Size() == 0);
    return 0;
}
