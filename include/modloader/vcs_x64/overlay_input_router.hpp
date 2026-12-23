#pragma once

#if !defined(_WIN64)
#error The VCS overlay input router is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <cstddef>
#include <cstdint>

#include <modloader/vcs_x64/overlay_runtime.hpp>

namespace modloader { namespace vcs_x64 { namespace overlay {

enum class InputEventType : std::uint16_t {
    KeyDown = 1,
    KeyUp = 2,
    Text = 3,
    MouseMove = 4,
    MouseButtonDown = 5,
    MouseButtonUp = 6,
    MouseWheel = 7,
    FocusGained = 8,
    FocusLost = 9,
    MouseLeave = 10
};

// Pointer-free event payload. Coordinates are client-area pixels; code is a
// virtual-key code, UTF-16 code unit, or mouse-button index as selected by type.
struct InputEvent {
    OverlayHandle target{};
    InputEventType type = InputEventType::KeyDown;
    std::uint16_t flags = 0;
    std::uint32_t code = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t value = 0;
    std::uint32_t modifiers = 0;
    std::uint64_t sequence = 0;
};

constexpr std::size_t kOverlayInputQueueCapacity = 256;

// Fixed-capacity host-local FIFO. Push/pop never allocate and never perform
// IPC or invoke plugin code. Overflow is counted and reported to the caller.
class InputEventQueue {
public:
    enum class Selection : std::uint8_t { Keep, Discard, Deliver };
    InputEventQueue() = default;
    InputEventQueue(const InputEventQueue&) = delete;
    InputEventQueue& operator=(const InputEventQueue&) = delete;

    bool TryPush(const InputEvent& input) {
        if (!input.target.IsValid() || !IsKnownEvent(input.type)) return false;
        AcquireSRWLockExclusive(&lock_);
        if (count_ == kOverlayInputQueueCapacity) {
            InterlockedIncrement64(&dropped_);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        InputEvent event = input;
        event.sequence = next_sequence_++;
        if (next_sequence_ == 0) next_sequence_ = 1;
        events_[tail_] = event;
        tail_ = (tail_ + 1) % kOverlayInputQueueCapacity;
        ++count_;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    void Clear() {
        AcquireSRWLockExclusive(&lock_);
        for (InputEvent& event : events_) event = {};
        head_ = 0;
        tail_ = 0;
        count_ = 0;
        ReleaseSRWLockExclusive(&lock_);
    }

    bool TryPop(InputEvent& output) {
        output = {};
        AcquireSRWLockExclusive(&lock_);
        if (count_ == 0) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        output = events_[head_];
        events_[head_] = {};
        head_ = (head_ + 1) % kOverlayInputQueueCapacity;
        --count_;
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    template <typename Selector>
    bool TryPopSelected(InputEvent& output, Selector selector) {
        output = {};
        AcquireSRWLockExclusive(&lock_);
        std::size_t offset = 0;
        while (offset < count_) {
            const std::size_t index =
                (head_ + offset) % kOverlayInputQueueCapacity;
            const Selection selection = selector(events_[index]);
            if (selection == Selection::Keep) {
                ++offset;
                continue;
            }

            const InputEvent selected = events_[index];
            for (std::size_t move = offset; move + 1 < count_; ++move) {
                const std::size_t destination =
                    (head_ + move) % kOverlayInputQueueCapacity;
                const std::size_t source =
                    (head_ + move + 1) % kOverlayInputQueueCapacity;
                events_[destination] = events_[source];
            }
            tail_ = (tail_ + kOverlayInputQueueCapacity - 1) %
                kOverlayInputQueueCapacity;
            events_[tail_] = {};
            --count_;

            if (selection == Selection::Deliver) {
                output = selected;
                ReleaseSRWLockExclusive(&lock_);
                return true;
            }
        }
        ReleaseSRWLockExclusive(&lock_);
        return false;
    }

    std::size_t Size() const {
        AcquireSRWLockShared(&lock_);
        const std::size_t size = count_;
        ReleaseSRWLockShared(&lock_);
        return size;
    }

    std::uint64_t DroppedCount() const {
        return static_cast<std::uint64_t>(
            InterlockedCompareExchange64(
                const_cast<volatile LONG64*>(&dropped_), 0, 0));
    }

private:
    static bool IsKnownEvent(InputEventType type) {
        switch (type) {
        case InputEventType::KeyDown:
        case InputEventType::KeyUp:
        case InputEventType::Text:
        case InputEventType::MouseMove:
        case InputEventType::MouseButtonDown:
        case InputEventType::MouseButtonUp:
        case InputEventType::MouseWheel:
        case InputEventType::FocusGained:
        case InputEventType::FocusLost:
        case InputEventType::MouseLeave:
            return true;
        default:
            return false;
        }
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    InputEvent events_[kOverlayInputQueueCapacity]{};
    std::size_t head_ = 0;
    std::size_t tail_ = 0;
    std::size_t count_ = 0;
    std::uint64_t next_sequence_ = 1;
    volatile LONG64 dropped_ = 0;
};

// Routes an input event only when a visible overlay currently requests the
// corresponding input class. A full queue returns false so the host can
// forward the native message to the game instead of swallowing undelivered input.
class InputRouter {
public:
    InputRouter(const OverlayRegistry& registry, InputEventQueue& queue)
        : registry_(registry), queue_(queue) {}

    bool Route(InputEvent event) {
        if (IsFocusEvent(event.type))
            return RouteFocusEvent(event.type);
        const std::uint32_t capture = CaptureForEvent(event.type);
        if (capture == CaptureNone) return false;
        OverlaySnapshot target{};
        if (!registry_.FindInputTargetSnapshot(capture, target)) return false;
        event.target = target.handle;
        return queue_.TryPush(event);
    }

    bool RouteFocusEvent(InputEventType type) {
        if (!IsFocusEvent(type)) return false;
        // A focus transition invalidates queued key/button state. Reset the
        // queue first so every visible overlay receives the lifecycle event.
        queue_.Clear();
        OverlaySnapshot visible[kMaxRegisteredOverlays]{};
        const std::size_t visible_count = registry_.CopyVisibleSnapshots(
            visible, kMaxRegisteredOverlays);
        bool queued_all = visible_count <= kMaxRegisteredOverlays;
        const std::size_t count = visible_count < kMaxRegisteredOverlays
            ? visible_count : kMaxRegisteredOverlays;
        for (std::size_t i = 0; i < count; ++i) {
            InputEvent event{};
            event.target = visible[i].handle;
            event.type = type;
            if (!queue_.TryPush(event)) queued_all = false;
        }
        return queued_all;
    }

    bool TryPop(InputEvent& output) {
        output = {};
        InputEvent candidate{};
        while (queue_.TryPop(candidate)) {
            OverlaySnapshot current{};
            if (!registry_.GetSnapshot(candidate.target, current) ||
                !current.visible)
                continue;
            if (IsFocusEvent(candidate.type) ||
                candidate.type == InputEventType::MouseLeave) {
                output = candidate;
                return true;
            }
            const std::uint32_t capture = CaptureForEvent(candidate.type);
            OverlaySnapshot current_target{};
            if (capture != CaptureNone &&
                (current.input_capture & capture) != 0 &&
                registry_.FindInputTargetSnapshot(capture, current_target) &&
                current_target.handle.token == candidate.target.token &&
                current_target.handle.generation == candidate.target.generation) {
                output = candidate;
                return true;
            }
        }
        return false;
    }

    bool TryPopForOwner(std::uint64_t owner_id,
                        std::uint32_t owner_generation,
                        InputEvent& output) {
        output = {};
        if (owner_id == 0 || owner_generation == 0) return false;
        return queue_.TryPopSelected(output,
            [this, owner_id, owner_generation](const InputEvent& candidate) {
                OverlaySnapshot current{};
                if (!registry_.GetSnapshot(candidate.target, current) ||
                    !current.visible)
                    return InputEventQueue::Selection::Discard;

                const bool lifecycle_event = IsFocusEvent(candidate.type) ||
                    candidate.type == InputEventType::MouseLeave;
                if (!lifecycle_event) {
                    const std::uint32_t capture = CaptureForEvent(candidate.type);
                    OverlaySnapshot target{};
                    if (capture == CaptureNone ||
                        (current.input_capture & capture) == 0 ||
                        !registry_.FindInputTargetSnapshot(capture, target) ||
                        target.handle.token != candidate.target.token ||
                        target.handle.generation != candidate.target.generation)
                        return InputEventQueue::Selection::Discard;
                }
                if (current.owner_id == owner_id &&
                    current.owner_generation == owner_generation)
                    return InputEventQueue::Selection::Deliver;
                return InputEventQueue::Selection::Keep;
            });
    }

private:
    static bool IsFocusEvent(InputEventType type) {
        return type == InputEventType::FocusGained ||
            type == InputEventType::FocusLost;
    }

    static std::uint32_t CaptureForEvent(InputEventType type) {
        switch (type) {
        case InputEventType::KeyDown:
        case InputEventType::KeyUp:
            return CaptureKeyboard;
        case InputEventType::Text:
            return CaptureText;
        case InputEventType::MouseMove:
        case InputEventType::MouseButtonDown:
        case InputEventType::MouseButtonUp:
        case InputEventType::MouseWheel:
        case InputEventType::MouseLeave:
            return CaptureMouse;
        default:
            return CaptureNone;
        }
    }

    const OverlayRegistry& registry_;
    InputEventQueue& queue_;
};

}}} // namespace modloader::vcs_x64::overlay
