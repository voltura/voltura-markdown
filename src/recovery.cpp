#include "editor-tools.h"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <stdexcept>

namespace vm {
namespace {
bool validRecoveryUtf8(std::string_view bytes) {
    return bytes.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                                (int)bytes.size(), nullptr, 0) > 0;
}
std::string recoveryUtf8(std::wstring_view value) {
    if (value.empty())
        return {};
    auto encode = [&](char *buffer, int size) {
        return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), (int)value.size(), buffer,
                                   size, nullptr, nullptr);
    };
    int size = encode(nullptr, 0);
    if (!size || value.find(L'\0') != value.npos)
        throw std::runtime_error("Recovery cannot store a null or incomplete Unicode character.");
    std::string result(size, 0);
    if (encode(result.data(), size) != size)
        throw std::runtime_error("Could not encode the complete recovery checkpoint.");
    return result;
}

constexpr uint64_t maxBytes = 128 * 1024 * 1024;
bool readHeader(std::ifstream &in, std::string &path, uint64_t &size) {
    // Limit malformed headers as well as payloads. Version one did not record
    // a body size and remains readable for upgrades from earlier releases.
    char line[32]{};
    auto headerLine = [&] {
        return in.getline(line, sizeof(line)) && !in.eof() &&
               (std::streamsize)strlen(line) + 1 == in.gcount();
    };
    if (!headerLine())
        return false;
    bool legacy = std::string_view(line) == "VMD-DRAFT-1";
    if (!legacy && std::string_view(line) != "VMD-DRAFT-2")
        return false;
    auto number = [&](uint64_t &value) {
        if (!headerLine())
            return false;
        auto end = line + strlen(line);
        auto result = std::from_chars(line, end, value);
        return result.ec == std::errc{} && result.ptr == end;
    };
    uint64_t n = 0, body = 0;
    if (!number(n) || n > 131072 || (!legacy && !number(body)))
        return false;
    path.resize((size_t)n);
    if (!in.read(path.data(), (std::streamsize)n) || !validRecoveryUtf8(path) || path.find('\0') != path.npos)
        return false;
    auto header = (uint64_t)in.tellg();
    if (header > size || (!legacy && size - header != body))
        return false;
    size -= header;
    return true;
}
} // namespace
std::filesystem::path DraftRecovery::folder() {
    wchar_t path[32768]{};
    auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, 32768);
    if (!n || n >= 32768)
        throw std::runtime_error("Local application data is unavailable.");
    return std::filesystem::path(path) / L"Voltura" / L"Markdown" / L"Recovery";
}
DraftRecovery::DraftRecovery() {
    snapshot = folder() / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()) +
                           L"-" + std::to_wstring((uintptr_t)this) + L".draft");
    temporary = snapshot;
    temporary += L".tmp";
}
void DraftRecovery::write(std::wstring_view text, const std::filesystem::path &original) {
    std::lock_guard lock(mutex);
    if (closed)
        return;
    if (text.size() > 64 * 1024 * 1024)
        throw std::runtime_error(
            "Recovery is limited to 64 million UTF-16 characters. Save this large document explicitly.");
    std::filesystem::create_directories(snapshot.parent_path());
    auto path = recoveryUtf8(original.wstring()), body = recoveryUtf8(text);
    if (path.size() + body.size() + 64 > maxBytes || path.size() > 131072)
        throw std::runtime_error(
            "Recovery snapshots are limited to 128 MiB. Save this large document explicitly.");
    auto header = "VMD-DRAFT-2\n" + std::to_string(path.size()) + "\n" + std::to_string(body.size()) + "\n";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Could not create draft recovery data.");
    auto put = [&](const std::string &value) {
        DWORD n = 0;
        return WriteFile(file, value.data(), (DWORD)value.size(), &n, nullptr) && n == value.size();
    };
    bool complete = put(header) && put(path) && put(body) && FlushFileBuffers(file);
    CloseHandle(file);
    if (!complete || !MoveFileExW(temporary.c_str(), snapshot.c_str(),
                                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("Could not publish the new recovery checkpoint.");
    }
}
void DraftRecovery::clear(bool close) noexcept {
    std::lock_guard lock(mutex);
    closed = closed || close;
    DeleteFileW(snapshot.c_str());
    DeleteFileW(temporary.c_str());
}
std::vector<DraftRecovery::Draft> DraftRecovery::list() {
    std::vector<Draft> result;
    std::error_code ec;
    auto dir = folder();
    auto newer = [](const Draft &a, const Draft &b) {
        return a.modified > b.modified || (a.modified == b.modified && a.snapshot > b.snapshot);
    };
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        auto &entry = *it;
        if (entry.path().extension() != L".draft")
            continue;
        auto stamp = fileStamp(entry.path());
        if (stamp.error || stamp.size > maxBytes ||
            (result.size() == 100 && stamp.writeTime < result.back().modified))
            continue;
        auto filename = entry.path().filename().wstring();
        auto dash = filename.find('-');
        if (dash != filename.npos &&
            filename.substr(0, dash).find_first_not_of(L"0123456789") == filename.npos) {
            if (!dash || dash > 10)
                continue;
            uint64_t value = 0;
            for (size_t i = 0; i < dash; ++i)
                value = value * 10 + (filename[i] - L'0');
            if (value > MAXDWORD)
                continue;
            DWORD pid = (DWORD)value;
            HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!process)
                process = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (process) {
                auto live = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
                if (live) {
                    FILETIME created{}, exited{}, kernel{}, user{};
                    WIN32_FILE_ATTRIBUTE_DATA attributes{};
                    // A PID may now belong to a different process. A snapshot
                    // written before that process started cannot be its live draft.
                    if (GetProcessTimes(process, &created, &exited, &kernel, &user) &&
                        GetFileAttributesExW(entry.path().c_str(), GetFileExInfoStandard, &attributes) &&
                        CompareFileTime(&attributes.ftLastWriteTime, &created) < 0)
                        live = false;
                }
                CloseHandle(process);
                if (live)
                    continue;
            }
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::string path;
        uint64_t size = stamp.size;
        if (!readHeader(in, path, size))
            continue;
        std::string prefix((size_t)std::min<uint64_t>(size, 384), '\0');
        if (!in.read(prefix.data(), (std::streamsize)prefix.size()))
            continue;
        if (size > prefix.size()) {
            for (int i = 0; i < 3 && !validRecoveryUtf8(prefix); ++i)
                prefix.pop_back();
        }
        if (!validRecoveryUtf8(prefix) || prefix.find('\0') != prefix.npos)
            continue;
        auto excerpt = fromUtf8(prefix);
        auto first = excerpt.find_first_not_of(L"\r\n\t ");
        if (first != excerpt.npos)
            excerpt.erase(0, first);
        auto line = excerpt.find_first_of(L"\r\n");
        if (line != excerpt.npos)
            excerpt.resize(line);
        std::replace(excerpt.begin(), excerpt.end(), L'\t', L' ');
        Draft draft{entry.path(), fromUtf8(path), {}, std::move(excerpt), stamp.writeTime, size};
        result.insert(std::lower_bound(result.begin(), result.end(), draft, newer), std::move(draft));
        if (result.size() > 100)
            result.pop_back();
    }
    return result;
}
DraftRecovery::Draft DraftRecovery::read(const std::filesystem::path &snapshot) {
    uint64_t size = std::filesystem::file_size(snapshot);
    if (size > maxBytes)
        throw std::runtime_error("This recovery snapshot is too large.");
    std::ifstream in(snapshot, std::ios::binary);
    std::string path;
    if (!readHeader(in, path, size))
        throw std::runtime_error("This recovery snapshot is incomplete or invalid.");
    std::string text((size_t)size, '\0');
    if (!in.read(text.data(), (std::streamsize)size) || in.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("This recovery snapshot is incomplete.");
    if (!validRecoveryUtf8(text))
        throw std::runtime_error("This recovery snapshot contains invalid UTF-8.");
    return {snapshot, fromUtf8(path), fromUtf8(text)};
}
} // namespace vm
