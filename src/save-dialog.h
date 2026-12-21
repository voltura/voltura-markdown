#pragma once
#include "file-stamp.h"
#include <optional>

namespace vm {
struct SaveTarget {
    std::filesystem::path path;
    FileStamp stamp{ERROR_FILE_NOT_FOUND};
    bool matches(const FileStamp &current) const {
        return stamp == current || (stamp.missing() && current.missing());
    }
};
std::optional<SaveTarget> chooseSaveTarget(HWND owner, const std::filesystem::path &name, bool html);
} // namespace vm
