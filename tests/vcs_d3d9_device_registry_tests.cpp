#include <modloader/vcs_x64/d3d9_device_registry.hpp>
#include <cassert>
#include <cstdint>

using namespace modloader::vcs_x64::d3d9;

int main() {
    DeviceRegistry registry;
    DeviceHandle first{}, second{}, invalid{};
    bool quiescent = false;
    DeviceSnapshot snapshot{};

    assert(!registry.Attach(0, 0x1000, invalid));
    assert(!registry.Attach(0x1000, 0, invalid));
    assert(registry.Size() == 0);

    // Two devices have independent identities and resource generations.
    assert(registry.Attach(0x1000, 0xA000, first));
    assert(registry.Attach(0x2000, 0xB000, second));
    assert(first.IsValid() && second.IsValid());
    assert(first.token != second.token);
    assert(!registry.Attach(0x1000, 0xA000, invalid));
    assert(registry.Size() == 2);

    assert(registry.BeginDispatch(first, &snapshot));
    assert(snapshot.handle.token == first.token);
    assert(snapshot.device_identity == 0x1000);
    assert(snapshot.vtable_identity == 0xA000);
    assert(snapshot.device_generation == 1);
    assert(snapshot.active_dispatches == 1);
    assert(snapshot.state == DeviceState::Ready);

    // Reset blocks new callbacks, but cannot complete while a callback lease
    // is still active. Releasing the lease makes reset completion safe.
    assert(registry.BeginReset(first, quiescent));
    assert(!quiescent);
    assert(!registry.BeginDispatch(first));
    assert(!registry.CanCompleteReset(first));
    assert(!registry.CompleteReset(first, true));
    assert(registry.AbortReset(first));
    assert(registry.GetSnapshot(first, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.active_dispatches == 1);
    assert(registry.EndDispatch(first));
    assert(registry.BeginReset(first, quiescent) && quiescent);
    assert(!registry.MarkLost(first));
    assert(registry.CanCompleteReset(first));
    assert(registry.CompleteReset(first, true));
    assert(registry.GetSnapshot(first, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.device_generation == 2);
    assert(snapshot.active_dispatches == 0);

    // A failed Reset keeps the device unavailable until a later successful
    // Reset; the other device remains independently renderable.
    assert(registry.BeginReset(first, quiescent) && quiescent);
    assert(registry.CompleteReset(first, false));
    assert(registry.GetSnapshot(first, snapshot));
    assert(snapshot.state == DeviceState::Lost);
    assert(!registry.BeginDispatch(first));
    assert(registry.BeginDispatch(second));
    assert(registry.EndDispatch(second));
    assert(registry.BeginReset(first, quiescent) && quiescent);
    assert(registry.CompleteReset(first, true));
    assert(registry.GetSnapshot(first, snapshot));
    assert(snapshot.device_generation == 3);

    // A delayed DEVICELOST result from an older generation cannot poison
    // a device after a successful reset has advanced its generation.
    assert(registry.GetSnapshot(second, snapshot));
    const std::uint32_t stale_generation = snapshot.device_generation;
    assert(registry.MarkLost(second, stale_generation));
    assert(registry.BeginReset(second, quiescent) && quiescent);
    assert(registry.CompleteReset(second, true));
    assert(!registry.MarkLost(second, stale_generation));
    assert(registry.GetSnapshot(second, snapshot));
    assert(snapshot.state == DeviceState::Ready);
    assert(snapshot.device_generation == stale_generation + 1);
    // Retirement blocks new work and waits for active callbacks to drain.
    assert(registry.BeginDispatch(second));
    assert(registry.BeginRetire(second, quiescent));
    assert(!quiescent);
    assert(!registry.BeginDispatch(second));
    assert(!registry.FinalizeRetire(second));
    assert(registry.EndDispatch(second));
    assert(registry.FinalizeRetire(second));
    assert(!registry.GetSnapshot(second, snapshot));
    assert(!registry.EndDispatch(second));
    assert(registry.Size() == 1);

    // Reuse of the same COM address receives a new opaque identity.
    DeviceHandle replacement{};
    assert(registry.Attach(0x2000, 0xC000, replacement));
    assert(replacement.IsValid());
    assert(replacement.token != second.token);
    assert(registry.GetSnapshot(replacement, snapshot));
    assert(snapshot.vtable_identity == 0xC000);
    assert(snapshot.device_generation == 1);

    assert(registry.BeginRetire(first, quiescent) && quiescent);
    assert(registry.FinalizeRetire(first));
    assert(registry.BeginRetire(replacement, quiescent) && quiescent);
    assert(registry.FinalizeRetire(replacement));
    assert(registry.Size() == 0);
    assert(!registry.BeginDispatch(first));
    return 0;
}
