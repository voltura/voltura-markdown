#pragma once
#include "background.h"
#include <mutex>

namespace vm {
// A Win32 notification is just a wake-up. The result lives in its request,
// never in LPARAM. Cancelling revokes the target before its HWND can be reused.
// A slow file open or a cancelled parse cannot hold up closing the window.
template <class Result> class WindowJob {
    struct Request {
        std::mutex mutex;
        HWND target;
        std::unique_ptr<Result> result;
        std::atomic_bool cancelled = false;
        bool ready = false;
        void complete(UINT message) {
            std::lock_guard lock(mutex);
            if (target && !cancelled.load()) {
                ready = true;
                PostMessageW(target, message, 0, 0);
            }
        }
    };
    std::shared_ptr<Request> current;

  public:
    WindowJob() = default;
    WindowJob(const WindowJob &) = delete;
    WindowJob &operator=(const WindowJob &) = delete;
    ~WindowJob() {
        cancel();
    }
    void cancel() {
        if (auto request = std::move(current)) {
            request->cancelled.store(true);
            std::lock_guard lock(request->mutex);
            request->target = nullptr;
        }
    }
    template <bool MayBlock = false, class Work>
    void start(HWND target, UINT message, std::unique_ptr<Result> result, Work work) {
        cancel();
        auto request = std::make_shared<Request>();
        request->target = target;
        request->result = std::move(result);
        current = request;
        if (!submitWork<MayBlock>([request, message, work = std::move(work)]() noexcept {
                if (request->cancelled.load())
                    return;
                try {
                    work(request->result.get(), &request->cancelled);
                } catch (...) {
                    // Requests are initialized to a displayable failure state.
                }
                request->complete(message);
            }))
            request->complete(message);
    }
    std::unique_ptr<Result> take() {
        auto request = current;
        if (!request)
            return {};
        std::lock_guard lock(request->mutex);
        if (!request->ready)
            return {};
        current.reset();
        return std::move(request->result);
    }
};
} // namespace vm
