#pragma once
#include "document.h"
#include <new>
#include <utility>

namespace vm {
// No UI pointers in a work item. Only the job and immutable inputs cross the
// thread boundary. The OS pool reuses workers between successive revisions.
template <bool MayBlock = false, class Work> bool submitWork(Work work) {
    auto task = new (std::nothrow) Work(std::move(work));
    if (!task)
        return false;
    auto run = []([[maybe_unused]] PTP_CALLBACK_INSTANCE instance, void *raw) noexcept {
        if constexpr (MayBlock)
            CallbackMayRunLong(instance);
        std::unique_ptr<Work> owned(static_cast<Work *>(raw));
        (*owned)();
    };
    if (TrySubmitThreadpoolCallback(run, task, nullptr))
        return true;
    delete task;
    return false;
}

template <class Job, class Work> void startJob(std::shared_ptr<Job> job, Work work) {
    if (submitWork([job, work = std::move(work)]() mutable noexcept {
            try {
                work();
            } catch (const std::exception &e) {
                try {
                    job->error = fromUtf8(e.what());
                } catch (...) {
                    job->error = L"Failed";
                }
            } catch (...) {
                job->error = L"Failed";
            }
            job->done.store(true, std::memory_order_release);
        }))
        return;
    job->error = L"Windows could not schedule this action. Please retry.";
    job->done.store(true, std::memory_order_release);
}
} // namespace vm
