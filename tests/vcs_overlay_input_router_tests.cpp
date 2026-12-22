#include <modloader/vcs_x64/overlay_input_router.hpp>
#include <cassert>
#include <cstdint>

using namespace modloader::vcs_x64::overlay;

int main() {
    OverlayRegistry registry;
    InputEventQueue queue;
    InputRouter router(registry, queue);
    OverlayHandle low{}, high{};
    InputEvent output{};

    assert(registry.Register(1, 1, 10, low));
    assert(registry.Register(2, 1, 20, high));
    assert(registry.SetVisible(low, true));
    assert(registry.SetVisible(high, true));
    assert(registry.SetInputCapture(low, CaptureKeyboard | CaptureMouse));
    assert(registry.SetInputCapture(high, CaptureKeyboard | CaptureText));

    // The highest visible overlay requesting a given class receives the event.
    InputEvent key{};
    key.type = InputEventType::KeyDown;
    key.code = 0x41;
    key.modifiers = 1;
    assert(router.Route(key));
    assert(queue.Size() == 1);
    assert(router.TryPop(output));
    assert(output.target.token == high.token);
    assert(output.type == InputEventType::KeyDown);
    assert(output.code == 0x41);
    assert(output.sequence == 1);

    // Input classes are independent: mouse falls through to the lower overlay.
    InputEvent mouse{};
    mouse.type = InputEventType::MouseMove;
    mouse.x = 320;
    mouse.y = 240;
    assert(router.Route(mouse));
    assert(router.TryPop(output));
    assert(output.target.token == low.token);
    assert(output.x == 320 && output.y == 240);

    InputEvent text{};
    text.type = InputEventType::Text;
    text.code = 0x20AC;
    assert(router.Route(text));
    assert(router.TryPop(output));
    assert(output.target.token == high.token);
    assert(output.code == 0x20AC);

    // If a higher overlay takes capture after an event was queued, the stale
    // event is not delivered to the former target.
    assert(router.Route(key));
    OverlayHandle highest{};
    assert(registry.Register(3, 1, 30, highest));
    assert(registry.SetVisible(highest, true));
    assert(registry.SetInputCapture(highest, CaptureKeyboard));
    assert(!router.TryPop(output));
    assert(router.Route(key));
    assert(router.TryPop(output));
    assert(output.target.token == highest.token);

    // Removing the highest overlay restores the previous keyboard target.
    assert(registry.Unregister(highest));
    assert(router.Route(key));
    assert(router.TryPop(output));
    assert(output.target.token == high.token);

    // Owner polling leaves other modules' valid events queued and preserves
    // their FIFO order, while stale events are discarded. Clear the earlier
    // test overlay's keyboard capture so the new owner can become the target.
    assert(registry.SetInputCapture(high, CaptureNone));
    InputEventQueue owner_queue;
    InputRouter owner_router(registry, owner_queue);
    OverlayHandle owner_a{}, owner_b{};
    assert(registry.Register(101, 1, 10, owner_a));
    assert(registry.Register(202, 1, 20, owner_b));
    assert(registry.SetVisible(owner_a, true));
    assert(registry.SetVisible(owner_b, true));
    assert(registry.SetInputCapture(owner_a, CaptureKeyboard));
    assert(registry.SetInputCapture(owner_b, CaptureMouse));
    assert(owner_router.Route(key));
    assert(owner_router.Route(mouse));
    assert(owner_router.TryPopForOwner(202, 1, output));
    assert(output.target.token == owner_b.token);
    assert(owner_queue.Size() == 1);
    assert(owner_router.TryPopForOwner(101, 1, output));
    assert(output.target.token == owner_a.token);
    assert(owner_queue.Size() == 0);
    assert(!owner_router.TryPopForOwner(0, 1, output));
    assert(registry.Unregister(owner_a));
    assert(registry.Unregister(owner_b));

    // Hiding an overlay releases capture; queued events for it are discarded
    // instead of being delivered to an unloaded or hidden UI.
    assert(registry.SetInputCapture(high, CaptureKeyboard));
    assert(router.Route(key));
    assert(registry.SetVisible(high, false));
    assert(!router.TryPop(output));
    assert(router.Route(key));
    assert(router.TryPop(output));
    assert(output.target.token == low.token);
    assert(registry.SetInputCapture(low, CaptureNone));
    assert(!router.Route(key));

    // An event type outside the contract is never swallowed.
    InputEvent unknown{};
    unknown.type = static_cast<InputEventType>(0xFFFF);
    assert(!router.Route(unknown));

    // Saturation is bounded. Once full, Route returns false so the WndProc
    // integration can forward that message to the game.
    assert(registry.SetInputCapture(low, CaptureKeyboard));
    for (std::size_t i = 0; i < kOverlayInputQueueCapacity; ++i)
        assert(router.Route(key));
    assert(queue.Size() == kOverlayInputQueueCapacity);
    assert(!router.Route(key));
    assert(queue.Size() == kOverlayInputQueueCapacity);
    assert(queue.DroppedCount() == 1);

    // FIFO sequence numbers remain monotonic and the queue recovers after drain.
    std::uint64_t previous_sequence = 0;
    for (std::size_t i = 0; i < kOverlayInputQueueCapacity; ++i) {
        assert(router.TryPop(output));
        assert(output.target.token == low.token);
        assert(output.sequence > previous_sequence);
        previous_sequence = output.sequence;
    }
    assert(queue.Size() == 0);
    assert(!router.TryPop(output));

    // A module generation teardown makes queued events stale and unobservable.
    assert(router.Route(key));
    assert(registry.UnregisterOwner(1, 1) == 1);
    assert(!router.TryPop(output));
    assert(!router.Route(key));
    return 0;
}
