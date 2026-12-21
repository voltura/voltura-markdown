#pragma once
#include "file-stamp.h"
#include <memory>
#include <optional>

namespace vm {
// A pending probe owns no window or App pointers. Dropping the shared state
// on a document change detaches that file's result from the next session.
class FileWatch {
    struct State {
        std::filesystem::path path;
        HANDLE notification = INVALID_HANDLE_VALUE;
        FileStamp stamp;
        std::atomic_bool ready = false;
        bool started = false;
        ~State() {
            if (notification != INVALID_HANDLE_VALUE)
                FindCloseChangeNotification(notification);
        }
        void check() noexcept {
            if (!started) {
                started = true;
                try {
                    // Network providers may queue a long-lived remote request for
                    // each directory watch. Keep the metadata fallback there.
                    if (path.is_absolute() && GetDriveTypeW(path.root_path().c_str()) == DRIVE_FIXED)
                        notification = FindFirstChangeNotificationW(
                            path.parent_path().c_str(), FALSE,
                            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE |
                                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES);
                } catch (...) {
                    notification = INVALID_HANDLE_VALUE;
                }
            } else if (notification != INVALID_HANDLE_VALUE &&
                       WaitForSingleObject(notification, 0) != WAIT_TIMEOUT &&
                       !FindNextChangeNotification(notification)) {
                FindCloseChangeNotification(notification);
                notification = INVALID_HANDLE_VALUE;
            }
            stamp = fileStamp(path);
            ready.store(true, std::memory_order_release);
        }
    };
    std::shared_ptr<State> state;
    unsigned idleTicks = 0;
    bool pending = false;
    static void CALLBACK probe(PTP_CALLBACK_INSTANCE, void *data) {
        std::unique_ptr<std::shared_ptr<State>> work(static_cast<std::shared_ptr<State> *>(data));
        (*work)->check();
    }

  public:
    void reset() {
        state.reset();
        idleTicks = 0;
        pending = false;
    }

    std::optional<FileStamp> poll(const std::filesystem::path &path) {
        std::optional<FileStamp> result;
        if (pending) {
            if (!state->ready.load(std::memory_order_acquire))
                return {};
            result = state->stamp;
            pending = false;
        }
        // Check periodically even for a quiet directory (renamed parent, lost
        // notifications). A directory event by itself never triggers a prompt.
        if (state && state->notification != INVALID_HANDLE_VALUE &&
            WaitForSingleObject(state->notification, 0) == WAIT_TIMEOUT && ++idleTicks < 8)
            return result;
        idleTicks = 0;
        try {
            if (!state) {
                auto next = std::make_shared<State>();
                next->path = path;
                state = std::move(next);
            }
            state->ready.store(false, std::memory_order_relaxed);
            auto work = new std::shared_ptr<State>(state);
            pending = TrySubmitThreadpoolCallback(probe, work, nullptr) != FALSE;
            if (!pending)
                delete work;
        } catch (const std::bad_alloc &) {
            // Retry on a subsequent timer tick.
        }
        return result;
    }
};
} // namespace vm
