#pragma once

#if !defined(_WIN64)
#error The VCS engine dispatcher is host-side and requires a 64-bit Windows process.
#endif

#include <Windows.h>
#include <cstddef>
#include <new>

namespace modloader { namespace vcs_x64 {

// Executes short engine-facing callbacks on the owning game-window thread.
// Bridge workers enqueue a task and wake the window thread with WM_NULL; the
// window subclass and the D3D9 Present path both pump this queue when they run
// on that owner thread. Callback context must remain valid until Invoke returns.
class EngineDispatcher {
public:
    using TaskCallback = bool(*)(void* context);
    static constexpr DWORD kDefaultTimeoutMs = 230000;
    static constexpr std::size_t kQueueCapacity = 64;
    static constexpr std::size_t kTasksPerPump = 8;

    EngineDispatcher() = default;
    EngineDispatcher(const EngineDispatcher&) = delete;
    EngineDispatcher& operator=(const EngineDispatcher&) = delete;

    bool SetWindow(HWND window) {
        if (!window || !IsWindow(window)) return false;
        DWORD process_id = 0;
        const DWORD thread_id = GetWindowThreadProcessId(window, &process_id);
        if (!thread_id || process_id != GetCurrentProcessId()) return false;

        AcquireSRWLockExclusive(&lock_);
        if (window_ && window_ != window) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        if (!window_) {
            window_ = window;
            window_thread_id_ = thread_id;
            owner_thread_id_ = 0; // enabled only after Present confirms this thread
            InterlockedExchange(&mismatch_detected_, 0);
            InterlockedExchange(&mismatch_logged_, 0);
        } else if (window_thread_id_ != thread_id) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool ClearWindow(HWND window) {
        Task* cancelled[kQueueCapacity]{};
        std::size_t cancelled_count = 0;
        AcquireSRWLockExclusive(&lock_);
        if (!window_ || (window && window_ != window)) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        window_ = nullptr;
        window_thread_id_ = 0;
        owner_thread_id_ = 0;
        InterlockedExchange(&mismatch_detected_, 0);
        InterlockedExchange(&mismatch_logged_, 0);
        while (count_ != 0) {
            cancelled[cancelled_count++] = queue_[head_];
            queue_[head_] = nullptr;
            head_ = (head_ + 1) % kQueueCapacity;
            --count_;
        }
        tail_ = head_;
        ReleaseSRWLockExclusive(&lock_);

        for (std::size_t i = 0; i < cancelled_count; ++i) {
            Task* task = cancelled[i];
            const LONG previous = InterlockedCompareExchange(
                &task->state, kCancelled, kQueued);
            if (previous == kQueued || previous == kCancelled)
                SetEvent(task->completed);
            ReleaseTask(task); // release the queue's reference
        }
        return true;
    }

    bool Invoke(TaskCallback callback, void* context,
                DWORD timeout_ms = kDefaultTimeoutMs) {
        if (!callback) return false;

        HWND window = nullptr;
        DWORD owner_thread_id = 0;
        AcquireSRWLockShared(&lock_);
        window = window_;
        owner_thread_id = owner_thread_id_;
        ReleaseSRWLockShared(&lock_);
        if (!window || !owner_thread_id) return false;

        if (GetCurrentThreadId() == owner_thread_id) {
            try {
                return callback(context);
            } catch (...) {
                return false;
            }
        }

        Task* task = new (std::nothrow) Task();
        if (!task) return false;
        task->completed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!task->completed) {
            delete task;
            return false;
        }
        task->callback = callback;
        task->context = context;
        task->references = 2; // caller + queue
        task->state = kQueued;

        AcquireSRWLockExclusive(&lock_);
        if (window_ != window || owner_thread_id_ != owner_thread_id ||
            count_ == kQueueCapacity) {
            ReleaseSRWLockExclusive(&lock_);
            ReleaseTask(task);
            ReleaseTask(task);
            return false;
        }
        queue_[tail_] = task;
        tail_ = (tail_ + 1) % kQueueCapacity;
        ++count_;
        ReleaseSRWLockExclusive(&lock_);

        if (!PostMessageW(window, WM_NULL, 0, 0))
            return CancelAndRelease(task);

        const DWORD wait_result = WaitForSingleObject(task->completed, timeout_ms);
        if (wait_result == WAIT_OBJECT_0) {
            const bool result = task->result;
            ReleaseTask(task);
            return result;
        }
        return CancelAndRelease(task);
    }

    std::size_t Pump(std::size_t maximum_tasks = kTasksPerPump) {
        DWORD owner_thread_id = 0;
        AcquireSRWLockShared(&lock_);
        owner_thread_id = owner_thread_id_;
        ReleaseSRWLockShared(&lock_);
        if (!owner_thread_id || GetCurrentThreadId() != owner_thread_id)
            return 0;

        std::size_t processed = 0;
        while (processed < maximum_tasks) {
            Task* task = nullptr;
            LONG previous = kCancelled;
            AcquireSRWLockExclusive(&lock_);
            if (window_ && owner_thread_id_ == GetCurrentThreadId() &&
                count_ != 0) {
                task = queue_[head_];
                queue_[head_] = nullptr;
                head_ = (head_ + 1) % kQueueCapacity;
                --count_;
                // Mark the task running before releasing the same lock used by
                // ClearWindow, so teardown cannot dequeue a new task afterward.
                previous = InterlockedCompareExchange(
                    &task->state, kRunning, kQueued);
            }
            ReleaseSRWLockExclusive(&lock_);
            if (!task) break;

            if (previous == kQueued) {
                bool result = false;
                try {
                    result = task->callback && task->callback(task->context);
                } catch (...) {
                    result = false;
                }
                task->result = result;
                InterlockedExchange(&task->state, kCompleted);
            }
            SetEvent(task->completed);
            ReleaseTask(task); // release the queue's reference
            ++processed;
        }
        return processed;
    }

    std::size_t PendingCount() const {
        AcquireSRWLockShared(&lock_);
        const std::size_t result = count_;
        ReleaseSRWLockShared(&lock_);
        return result;
    }

    bool ConfirmRenderThread(DWORD render_thread_id) {
        AcquireSRWLockExclusive(&lock_);
        if (!window_ || !window_thread_id_) {
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        if (render_thread_id != window_thread_id_) {
            owner_thread_id_ = 0;
            InterlockedExchange(&mismatch_detected_, 1);
            ReleaseSRWLockExclusive(&lock_);
            return false;
        }
        owner_thread_id_ = render_thread_id;
        InterlockedExchange(&mismatch_detected_, 0);
        ReleaseSRWLockExclusive(&lock_);
        return true;
    }

    bool MarkThreadMismatchLogged() {
        if (InterlockedCompareExchange(&mismatch_detected_, 0, 0) == 0)
            return false;
        return InterlockedCompareExchange(&mismatch_logged_, 1, 0) == 0;
    }

    DWORD WindowThreadId() const {
        AcquireSRWLockShared(&lock_);
        const DWORD result = window_thread_id_;
        ReleaseSRWLockShared(&lock_);
        return result;
    }

    DWORD OwnerThreadId() const {
        AcquireSRWLockShared(&lock_);
        const DWORD result = owner_thread_id_;
        ReleaseSRWLockShared(&lock_);
        return result;
    }

private:
    enum TaskState : LONG {
        kQueued = 0,
        kRunning = 1,
        kCompleted = 2,
        kCancelled = 3
    };

    struct Task {
        volatile LONG references = 0;
        volatile LONG state = kQueued;
        HANDLE completed = nullptr;
        TaskCallback callback = nullptr;
        void* context = nullptr;
        bool result = false;
    };

    static void ReleaseTask(Task* task) {
        if (task && InterlockedDecrement(&task->references) == 0) {
            if (task->completed) CloseHandle(task->completed);
            delete task;
        }
    }

    bool RemoveQueuedTask(Task* task) {
        bool removed = false;
        AcquireSRWLockExclusive(&lock_);
        for (std::size_t position = 0; position < count_; ++position) {
            const std::size_t index = (head_ + position) % kQueueCapacity;
            if (queue_[index] != task) continue;
            for (std::size_t shift = position; shift + 1 < count_; ++shift) {
                const std::size_t destination =
                    (head_ + shift) % kQueueCapacity;
                const std::size_t source =
                    (head_ + shift + 1) % kQueueCapacity;
                queue_[destination] = queue_[source];
            }
            tail_ = (tail_ + kQueueCapacity - 1) % kQueueCapacity;
            queue_[tail_] = nullptr;
            --count_;
            removed = true;
            break;
        }
        ReleaseSRWLockExclusive(&lock_);
        return removed;
    }

    bool CancelAndRelease(Task* task) {
        const LONG previous = InterlockedCompareExchange(
            &task->state, kCancelled, kQueued);
        if (previous == kQueued) {
            if (RemoveQueuedTask(task)) {
                SetEvent(task->completed);
                ReleaseTask(task); // queue reference
                ReleaseTask(task); // caller reference
                return false;
            }
            // Pump already dequeued it. It will observe kCancelled, skip the
            // callback, signal completion and release the queue reference.
            WaitForSingleObject(task->completed, INFINITE);
            ReleaseTask(task);
            return false;
        }
        if (previous == kCancelled) {
            WaitForSingleObject(task->completed, INFINITE);
            ReleaseTask(task);
            return false;
        }
        // Once the callback is running, wait for it to finish so its context
        // cannot outlive the caller's stack or other request-owned storage.
        WaitForSingleObject(task->completed, INFINITE);
        const bool result = task->result;
        ReleaseTask(task);
        return result;
    }

    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    HWND window_ = nullptr;
    DWORD window_thread_id_ = 0;
    DWORD owner_thread_id_ = 0;
    volatile LONG mismatch_detected_ = 0;
    volatile LONG mismatch_logged_ = 0;
    Task* queue_[kQueueCapacity]{};
    std::size_t head_ = 0;
    std::size_t tail_ = 0;
    std::size_t count_ = 0;
};

}} // namespace modloader::vcs_x64
