#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <windows.h>

namespace vm {
struct FileStamp {
    DWORD error = ERROR_SUCCESS;
    uint64_t writeTime = 0, size = 0, fileId = 0;
    DWORD volume = 0;
    // Available on NTFS even if a writer restores the original last-write time.
    uint64_t changeTime = 0;
    bool operator==(const FileStamp &) const = default;
    bool sameVersion(const FileStamp &other) const {
        return error == other.error && writeTime == other.writeTime && size == other.size &&
               fileId == other.fileId && volume == other.volume;
    }
    bool missing() const {
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
};

inline FileStamp fileStamp(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION data{};
    if (!GetFileInformationByHandle(file, &data))
        return {GetLastError()};
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return {ERROR_DIRECTORY};
    FILE_BASIC_INFO basic{};
    GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic));
    return {ERROR_SUCCESS,
            (uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime,
            (uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow,
            (uint64_t(data.nFileIndexHigh) << 32) | data.nFileIndexLow,
            data.dwVolumeSerialNumber,
            (uint64_t)basic.ChangeTime.QuadPart};
}

inline FileStamp fileStamp(const std::filesystem::path &path) {
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {GetLastError()};
    auto stamp = fileStamp(file);
    CloseHandle(file);
    return stamp;
}

// Obtain the identity, size and content from one open file. An atomic replacement
// can proceed during a read without mixing the old content and the new file ID.
inline std::string readFileBytes(const std::filesystem::path &path, FileStamp &stamp,
                                 const std::atomic_bool *cancel = nullptr, bool allowMissing = false) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE | (allowMissing ? 0 : FILE_SHARE_WRITE),
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        stamp = {GetLastError()};
        if (allowMissing && stamp.missing())
            return {};
        throw std::runtime_error("The file could not be opened.");
    }
    struct Close {
        HANDLE handle;
        ~Close() {
            CloseHandle(handle);
        }
    } close{file};
    stamp = fileStamp(file);
    if (stamp.error)
        throw std::runtime_error("The file could not be inspected.");
    if (stamp.size > 1000000000)
        throw std::runtime_error("The file is too large (1 GB byte limit).");
    if (cancel && cancel->load())
        throw std::runtime_error("Cancelled");
    std::string bytes((size_t)stamp.size, '\0');
    for (size_t at = 0; at < bytes.size();) {
        if (cancel && cancel->load())
            throw std::runtime_error("Cancelled");
        DWORD n = (DWORD)std::min<size_t>(1024 * 1024, bytes.size() - at), count = 0;
        if (!ReadFile(file, bytes.data() + at, n, &count, nullptr) || count != n)
            throw std::runtime_error("The file changed or could not be read completely.");
        at += n;
    }
    if (fileStamp(file) != stamp)
        throw std::runtime_error("The file changed while being read. Try again.");
    return bytes;
}
} // namespace vm
