#include "editor-analysis.h"
#include "parse-listener.h"
#include <algorithm>
#include <map>
#include <set>
#include <shlwapi.h>
#include <stdexcept>

namespace vm {
namespace {
struct DraftEvents final : ParseListener {
    bool heading = false;
    unsigned level = 0;
    size_t headingByte = 0, headingUnits = 0;
    std::wstring title;
    std::vector<HeadingEntry> headings;
    struct Reference {
        size_t location, length;
        std::wstring target;
        bool image;
    };
    std::vector<Reference> references;
    void enter(MD_BLOCKTYPE type, void *detail) override {
        if (type == MD_BLOCK_CODE)
            beginCode(*static_cast<MD_BLOCK_CODE_DETAIL *>(detail));
        if (type != MD_BLOCK_H)
            return;
        heading = true;
        auto &h = *static_cast<MD_BLOCK_H_DETAIL *>(detail);
        level = h.level;
        size_t at = h.source_begin;
        auto start = at ? bytes.rfind('\n', at - 1) : bytes.npos;
        start = start == bytes.npos ? 0 : start + 1;
        if (start < headingByte)
            headingByte = headingUnits = 0;
        while (headingByte < start) {
            auto c = (unsigned char)bytes[headingByte++];
            if ((c & 0xc0) != 0x80)
                headingUnits += c >= 0xf0 ? 2 : 1;
        }
        title.clear();
    }
    void leave(MD_BLOCKTYPE type) override {
        if (type == MD_BLOCK_CODE)
            endCode();
        if (type == MD_BLOCK_H) {
            heading = false;
            headings.push_back({headingUnits, level, title});
        }
    }
    void spanEnter(MD_SPANTYPE type, void *detail) override {
        if (type == MD_SPAN_A && !imageDepth)
            link(static_cast<MD_SPAN_A_DETAIL *>(detail)->href, false);
        if (type == MD_SPAN_IMG) {
            if (!imageDepth)
                link(static_cast<MD_SPAN_IMG_DETAIL *>(detail)->src, true);
            ++imageDepth;
        }
    }
    void spanLeave(MD_SPANTYPE type) override {
        if (type == MD_SPAN_IMG)
            --imageDepth;
    }
    void text(MD_TEXTTYPE type, const char *text, MD_SIZE size) override {
        locate(text, size);
        position += size;
        if (code)
            codeEnd = position;
        if (!heading)
            return;
        auto raw = std::string_view(text, size);
        size_t tag = raw.starts_with("</") ? 2 : 1;
        bool htmlBreak = !imageDepth && type == MD_TEXT_HTML && raw.starts_with("<") &&
                         raw.size() > tag + 2 && (raw[tag] == 'b' || raw[tag] == 'B') &&
                         (raw[tag + 1] == 'r' || raw[tag + 1] == 'R') &&
                         std::string_view(" \t\r\n\f/>").find(raw[tag + 2]) != std::string_view::npos;
        if (title.size() < 512 && (type != MD_TEXT_HTML || htmlBreak || imageDepth)) {
            size_t byteCount = std::min<size_t>(size, (512 - title.size()) * 4);
            while (byteCount < size && byteCount && ((unsigned char)text[byteCount] & 0xc0) == 0x80)
                --byteCount;
            auto value = type == MD_TEXT_NULLCHAR ? L"\uFFFD"
                         : type == MD_TEXT_SOFTBR || type == MD_TEXT_BR || htmlBreak
                             ? L" "
                             : fromUtf8(std::string_view(text, byteCount));
            if (type == MD_TEXT_ENTITY)
                value = entity(value);
            // Outline rows use tabs to separate command shortcut badges.
            // Heading whitespace belongs to the label, never to that UI syntax.
            std::replace(value.begin(), value.end(), L'\t', L' ');
            size_t count = std::min(value.size(), 512 - title.size());
            if (count && count < value.size() && value[count - 1] >= 0xd800 && value[count - 1] <= 0xdbff)
                --count;
            title.append(value, 0, count);
        }
    }
    std::vector<Diagnostic> issues;
    std::set<std::wstring_view, std::less<>> anchors;
    std::map<std::filesystem::path, std::pair<bool, bool>> localTargets;
    size_t omitted = 0;
    size_t position = 0;
    bool code = false;
    unsigned imageDepth = 0;
    wchar_t fence = 0;
    size_t fenceStart = 0, fenceLength = 0, codeEnd = 0;
    void locate(const char *s, size_t n) {
        auto address = (uintptr_t)s, base = (uintptr_t)bytes.data();
        if (address >= base && address <= base + bytes.size() && n <= base + bytes.size() - address)
            position = (size_t)(address - base);
    }
    void issue(size_t byte, size_t count, std::wstring message) {
        if (issues.size() >= 500) {
            ++omitted;
            return;
        }
        issues.push_back({byte, count, 0, std::move(message)});
    }
    size_t lineStart(size_t at) const {
        auto p = at ? bytes.rfind('\n', at - 1) : bytes.npos;
        return p == bytes.npos ? 0 : p + 1;
    }
    void beginCode(MD_BLOCK_CODE_DETAIL &detail) {
        code = true;
        fence = detail.fence_char;
        codeEnd = 0;
        if (!fence)
            return;
        // A text callback can stop before an inline code span's closing delimiters.
        // Block fences start on a later line, possibly after list/quote prefixes.
        size_t at = std::min(position, bytes.size());
        if (at && bytes[at - 1] != '\n') {
            auto end = bytes.find('\n', at);
            at = end == bytes.npos ? bytes.size() : end + 1;
        }
        fenceStart = bytes.npos;
        while (at < bytes.size()) {
            auto end = bytes.find('\n', at);
            if (end == bytes.npos)
                end = bytes.size();
            auto candidate = bytes.find(std::string(3, (char)fence), at);
            if (candidate < end && bytes.find_first_not_of(" \t>+-*0123456789.)", at) == candidate) {
                fenceStart = candidate;
                break;
            }
            at = end == bytes.size() ? end : end + 1;
        }
        if (fenceStart == bytes.npos) {
            fence = 0;
            return;
        }
        fenceLength = 0;
        while (fenceStart + fenceLength < bytes.size() && bytes[fenceStart + fenceLength] == fence)
            ++fenceLength;
    }
    void endCode() {
        if (fence) {
            auto openingEnd = bytes.find('\n', fenceStart);
            size_t candidate = codeEnd ? codeEnd : openingEnd == bytes.npos ? bytes.size() : openingEnd + 1;
            bool closed = false;
            if (candidate < bytes.size()) {
                auto end = bytes.find('\n', candidate);
                if (end == bytes.npos)
                    end = bytes.size();
                auto close = bytes.find(std::string(fenceLength, (char)fence), candidate);
                if (close < end) {
                    auto trailing = close;
                    while (trailing < end && bytes[trailing] == fence)
                        ++trailing;
                    closed = bytes.find_first_not_of(" \t\r", trailing) >= end;
                    if (closed)
                        position = end == bytes.size() ? end : end + 1;
                }
            }
            if (!closed)
                issue(fenceStart, fenceLength, L"Code fence has no closing fence.");
        }
        code = false;
        fence = 0;
    }
    void link(const MD_ATTRIBUTE &attribute, bool image) {
        auto previousPosition = position;
        locate(attribute.raw_text, attribute.raw_size);
        size_t location = position;
        position = previousPosition;
        std::wstring target;
        for (size_t i = 0; attribute.substr_offsets[i] < attribute.size; ++i) {
            auto part =
                fromUtf8(std::string_view(attribute.text + attribute.substr_offsets[i],
                                          attribute.substr_offsets[i + 1] - attribute.substr_offsets[i]));
            target += attribute.substr_types[i] == MD_TEXT_ENTITY ? entity(part) : part;
        }
        references.push_back({location, attribute.raw_size, std::move(target), image});
    }
    void inspect(const Document &doc, const std::atomic_bool &cancel, Reference &reference) {
        auto &[location, length, target, image] = reference;
        bool fragmentOnly = target.starts_with(L"#");
        if (!fragmentOnly) {
            auto fragment = target.find_first_of(L"#?");
            if (fragment != target.npos)
                target.resize(fragment);
        }
        std::wstring decoded(target.size() + 1, L'\0');
        DWORD size = (DWORD)decoded.size();
        if (SUCCEEDED(UrlUnescapeW(target.data(), decoded.data(), &size, URL_UNESCAPE_AS_UTF8)))
            target.assign(decoded.data(), size);
        if (fragmentOnly) {
            if (!image && target.size() > 1 && !anchors.contains(target.substr(1)))
                issue(location, length, L"Heading link has no target: " + target);
            return;
        }
        bool drivePath = target.size() >= 3 && iswalpha(target[0]) && target[1] == L':' &&
                         (target[2] == L'/' || target[2] == L'\\');
        if (target.empty() || target.starts_with(L"//") || target.starts_with(L"\\\\") ||
            (!drivePath && target.find(L':') != target.npos))
            return;
        auto path = std::filesystem::path(target);
        if (path.empty() || (path.is_relative() && doc.path.empty()))
            return;
        if (path.is_relative())
            path = doc.path.parent_path() / path;
        if (path.wstring().starts_with(L"\\\\"))
            return;
        auto root = path.root_path();
        if (!root.empty() && GetDriveTypeW(root.c_str()) == DRIVE_REMOTE)
            return;
        auto [cached, inserted] = localTargets.try_emplace(path.lexically_normal());
        if (inserted) {
            std::error_code ec;
            bool exists = std::filesystem::exists(path, ec);
            cached->second = {exists, (bool)ec};
        }
        if (cancel.load())
            return;
        if (cached->second.second)
            issue(location, length, L"Could not check local target: " + target);
        else if (!cached->second.first)
            issue(location, length, L"Local target does not exist: " + target);
    }
    std::vector<Diagnostic> finish(const Document &doc, const std::atomic_bool &cancel) {
        if (std::any_of(references.begin(), references.end(),
                        [](const Reference &r) { return !r.image && r.target.starts_with(L"#"); })) {
            visitBlocks(doc.blocks, [&](const Block &block) {
                if (block.anchor)
                    anchors.insert(*block.anchor);
                return !cancel.load();
            });
        }
        for (auto &ref : references) {
            if (cancel.load())
                return {};
            inspect(doc, cancel, ref);
        }
        std::sort(issues.begin(), issues.end(), [](auto &a, auto &b) { return a.offset < b.offset; });
        size_t byte = 0, offset = 0, line = 1;
        for (auto &issue : issues) {
            while (byte < issue.offset && byte < bytes.size()) {
                unsigned char c = (unsigned char)bytes[byte++];
                if (c == '\n')
                    ++line;
                if ((c & 0xc0) != 0x80)
                    offset += c >= 0xf0 ? 2 : 1;
            }
            issue.length = fromUtf8(std::string_view(bytes).substr(issue.offset, issue.length)).size();
            issue.offset = offset;
            issue.line = line;
        }
        if (omitted)
            issues.push_back(
                {0, 0, 1, std::to_wstring(omitted) + L" additional warnings; showing the first 500."});
        return std::move(issues);
    }
};
} // namespace

DraftModel analyzeDraft(std::wstring source, const std::filesystem::path &path,
                        const std::atomic_bool &cancel) {
    auto events = std::make_shared<DraftEvents>();
    DraftModel model;
    model.document =
        std::make_shared<Document>(parse(std::move(source), &cancel, 0xffffffff, true, events.get()));
    model.document->path = path;
    model.headings = std::move(events->headings);
    model.fences = sourceFences(model.document->source(), &cancel);
    if (!events->references.empty() || !events->issues.empty()) {
        model.validate = [events](const Document &doc, const std::atomic_bool &stop) {
            return events->finish(doc, stop);
        };
    }
    return model;
}
#ifdef VMD_TESTING
std::vector<Diagnostic> validateDraft(const Document &document, const std::atomic_bool &cancel) {
    if (cancel.load())
        return {};
    auto analysis = analyzeDraft(document.source(), document.path, cancel);
    return analysis.validate ? analysis.validate(document, cancel) : std::vector<Diagnostic>{};
}
std::vector<HeadingEntry> sourceOutline(std::wstring_view source) {
    std::atomic_bool cancel = false;
    return analyzeDraft(std::wstring(source), {}, cancel).headings;
}
#endif
} // namespace vm
