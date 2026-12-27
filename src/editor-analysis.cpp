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
    std::vector<HeadingEntry> headings;
    struct Reference {
        size_t location, length;
        std::wstring target;
        bool image;
    };
    std::vector<Reference> references;
    void enter(MD_BLOCKTYPE type, void *detail) override {
        if (type == MD_BLOCK_CODE) {
            auto &block = *static_cast<MD_BLOCK_CODE_DETAIL *>(detail);
            if (block.fence_char && !block.fence_closed)
                issue(block.fence_offset, block.fence_length, L"Code fence has no closing fence.");
        }
    }
    void leave(MD_BLOCKTYPE) override {}
    void title(unsigned level, size_t offset, std::wstring_view label) override {
        auto count = std::min<size_t>(label.size(), 512);
        if (count && IS_HIGH_SURROGATE(label[count - 1]))
            --count;
        std::wstring row(label.substr(0, count));
        for (auto &c : row)
            if (c == L'\r' || c == L'\n' || c == L'\t')
                c = L' ';
        headings.push_back({offset, level, std::move(row)});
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
    void text(MD_TEXTTYPE, const char *text, MD_SIZE size) override {
        locate(text, size);
        position += size;
    }
    std::vector<Diagnostic> issues;
    std::set<std::wstring_view, std::less<>> anchors;
    struct Target {
        bool exists = false, directory = false, error = false;
    };
    std::map<std::filesystem::path, Target> localTargets;
    size_t omitted = 0;
    size_t position = 0;
    unsigned imageDepth = 0;
    void locate(const char *s, size_t n) {
        auto address = (uintptr_t)s, base = (uintptr_t)bytes.data();
        if (address >= base && address <= base + bytes.size() && n <= base + bytes.size() - address)
            position = (size_t)(address - base);
    }
    void issue(size_t byte, size_t count, std::wstring message) {
        // Code issues arrive while parsing, link checks afterwards. Keep the
        // earliest 500 without collecting every message for a large document.
        auto before = [](const Diagnostic &a, const Diagnostic &b) { return a.offset < b.offset; };
        if (issues.size() == 500) {
            if (!omitted++)
                std::make_heap(issues.begin(), issues.end(), before);
            if (byte >= issues.front().offset)
                return;
            std::pop_heap(issues.begin(), issues.end(), before);
            issues.pop_back();
        }
        issues.push_back({byte, count, 0, std::move(message)});
        if (omitted)
            std::push_heap(issues.begin(), issues.end(), before);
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
            auto status = std::filesystem::status(path, ec);
            cached->second = {std::filesystem::exists(status), std::filesystem::is_directory(status),
                              ec && !std::filesystem::status_known(status)};
        }
        if (cancel.load())
            return;
        if (cached->second.error)
            issue(location, length, L"Could not check local target: " + target);
        else if (!cached->second.exists)
            issue(location, length, L"Local target does not exist: " + target);
        else if (image && cached->second.directory)
            issue(location, length, L"Image target is a folder: " + target);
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
        auto earlier = [](const Reference &a, const Reference &b) { return a.location < b.location; };
        if (!std::is_sorted(references.begin(), references.end(), earlier))
            std::stable_sort(references.begin(), references.end(), earlier);
        size_t previous = SIZE_MAX;
        for (auto &ref : references) {
            if (cancel.load())
                return {};
            if (ref.location == previous)
                continue;
            auto priorCount = issues.size() + omitted;
            inspect(doc, cancel, ref);
            if (issues.size() + omitted != priorCount)
                previous = ref.location;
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
            issues.push_back({0, 0, 0,
                              std::to_wstring(omitted) +
                                  (omitted == 1 ? L" additional warning. " : L" additional warnings. ") +
                                  L"Showing the first 500.",
                              omitted});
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
    size_t cursor = 0, line = 0;
    const auto &text = model.document->source();
    for (auto &entry : model.headings) {
        while (cursor < entry.offset && cursor < text.size()) {
            if (text[cursor++] == L'\n')
                line = cursor;
        }
        entry.offset = line;
    }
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
