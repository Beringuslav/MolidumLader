#include <modloader/vcs_x64/engine_dispatcher.hpp>
#include <cassert>

using modloader::vcs_x64::EngineDispatcher;

namespace {
EngineDispatcher* g_dispatcher = nullptr;

struct TaskContext {
    DWORD executed_thread = 0;
    LONG calls = 0;
    int value = 0;
};

bool RunTask(void* parameter) {
    auto* context = static_cast<TaskContext*>(parameter);
    context->executed_thread = GetCurrentThreadId();
    InterlockedIncrement(&context->calls);
    context->value = 42;
    return true;
}

struct InvokeRequest {
    EngineDispatcher* dispatcher = nullptr;
    TaskContext* context = nullptr;
    HANDLE completed = nullptr;
    DWORD timeout_ms = 5000;
    bool result = false;
    std::size_t wrong_thread_pump = 0;
};

DWORD WINAPI InvokeFromWorker(void* parameter) {
    auto* request = static_cast<InvokeRequest*>(parameter);
    request->wrong_thread_pump = request->dispatcher->Pump();
    request->result = request->dispatcher->Invoke(
        &RunTask, request->context, request->timeout_ms);
    SetEvent(request->completed);
    return 0;
}

LRESULT CALLBACK DispatcherWindowProc(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NULL && g_dispatcher) {
        g_dispatcher->Pump();
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void PumpMessagesUntil(HANDLE completed, DWORD timeout_ms) {
    const DWORD start = GetTickCount();
    while (WaitForSingleObject(completed, 0) != WAIT_OBJECT_0 &&
        GetTickCount() - start < timeout_ms) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    }
}
}

int main() {
    EngineDispatcher dispatcher;
    g_dispatcher = &dispatcher;

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t* class_name = L"MolidumEngineDispatcherTestWindow";
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &DispatcherWindowProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = class_name;
    assert(RegisterClassW(&window_class) != 0);

    HWND window = CreateWindowExW(0, class_name, L"", WS_OVERLAPPED,
        0, 0, 64, 64, nullptr, nullptr, instance, nullptr);
    assert(window != nullptr);
    assert(dispatcher.SetWindow(window));
    const DWORD owner_thread = GetCurrentThreadId();
    assert(dispatcher.WindowThreadId() == owner_thread);
    assert(dispatcher.OwnerThreadId() == 0);
    assert(!dispatcher.ConfirmRenderThread(owner_thread + 1));
    assert(dispatcher.OwnerThreadId() == 0);
    assert(dispatcher.MarkThreadMismatchLogged());
    assert(!dispatcher.MarkThreadMismatchLogged());
    assert(dispatcher.ConfirmRenderThread(owner_thread));
    assert(dispatcher.OwnerThreadId() == owner_thread);

    TaskContext worker_context{};
    HANDLE worker_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(worker_done != nullptr);
    InvokeRequest request{&dispatcher, &worker_context, worker_done, 5000, false, 0};
    HANDLE worker = CreateThread(nullptr, 0, &InvokeFromWorker,
        &request, 0, nullptr);
    assert(worker != nullptr);
    PumpMessagesUntil(worker_done, 5000);
    assert(WaitForSingleObject(worker_done, 0) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    assert(request.result);
    assert(request.wrong_thread_pump == 0);
    assert(worker_context.calls == 1);
    assert(worker_context.executed_thread == owner_thread);
    assert(worker_context.value == 42);
    assert(dispatcher.PendingCount() == 0);
    CloseHandle(worker);
    CloseHandle(worker_done);

    // Calls made by the owner thread execute directly without queueing.
    TaskContext direct_context{};
    assert(dispatcher.Invoke(&RunTask, &direct_context, 100));
    assert(direct_context.calls == 1);
    assert(direct_context.executed_thread == owner_thread);
    assert(dispatcher.PendingCount() == 0);

    // If the game thread does not pump before the deadline, a queued callback
    // is cancelled and its caller can safely release stack-owned context.
    TaskContext timeout_context{};
    worker_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(worker_done != nullptr);
    InvokeRequest timeout_request{
        &dispatcher, &timeout_context, worker_done, 25, true, 0};
    worker = CreateThread(nullptr, 0, &InvokeFromWorker,
        &timeout_request, 0, nullptr);
    assert(worker != nullptr);
    assert(WaitForSingleObject(worker_done, 5000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    assert(!timeout_request.result);
    assert(timeout_context.calls == 0);
    assert(dispatcher.PendingCount() == 0);
    CloseHandle(worker);
    CloseHandle(worker_done);

    // A window teardown cancels any queued tasks and wakes their waiters.
    TaskContext cancelled_context{};
    worker_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(worker_done != nullptr);
    InvokeRequest cancelled_request{
        &dispatcher, &cancelled_context, worker_done, 5000, true, 0};
    worker = CreateThread(nullptr, 0, &InvokeFromWorker,
        &cancelled_request, 0, nullptr);
    assert(worker != nullptr);
    for (unsigned attempt = 0;
         attempt < 500 && dispatcher.PendingCount() == 0; ++attempt)
        Sleep(1);
    assert(dispatcher.PendingCount() == 1);
    assert(dispatcher.ClearWindow(window));
    assert(WaitForSingleObject(worker_done, 5000) == WAIT_OBJECT_0);
    assert(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    assert(!cancelled_request.result);
    assert(cancelled_context.calls == 0);
    assert(dispatcher.PendingCount() == 0);
    CloseHandle(worker);
    CloseHandle(worker_done);

    DestroyWindow(window);
    assert(UnregisterClassW(class_name, instance));
    g_dispatcher = nullptr;
    return 0;
}
