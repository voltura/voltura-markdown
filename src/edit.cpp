#include "edit.h"
#include "line-endings.h"
#include "md4c.h"
#include <algorithm>
#include <array>
#include <cwctype>
#include <fstream>
#include <set>
#include <shlwapi.h>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace vm {
namespace {
// Preserve list structure when giving ordinary list text a heading level.
size_t listContent(std::wstring_view line, size_t start) {
    size_t i = start;
    for (;;) {
        size_t marker = i;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9')
            ++i;
        if (i == line.size() || i - marker > 9 ||
            (i == marker ? line[i] != '-' && line[i] != '*' && line[i] != '+'
                         : line[i] != '.' && line[i] != ')'))
            return marker;
        if (++i == line.size() || (line[i] != ' ' && line[i] != '\t'))
            return marker;
        auto content = line.find_first_not_of(L" \t", i);
        if (content == line.npos || content - i > 4)
            return marker;
        i = content;
        if (line.substr(i, 3) == L"[ ]" || line.substr(i, 3) == L"[x]" || line.substr(i, 3) == L"[X]") {
            if (i + 3 < line.size() && (line[i + 3] == ' ' || line[i + 3] == '\t')) {
                auto body = line.find_first_not_of(L" \t", i + 3);
                if (body != line.npos)
                    return body;
            }
        }
    }
}
void protectParagraph(std::wstring &line, size_t indent) {
    auto content = std::wstring_view(line).substr(indent);
    if (content.empty())
        return;
    size_t mark = 0;
    while (mark < content.size() && content[mark] >= '0' && content[mark] <= '9')
        ++mark;
    if (mark > 9 || mark == content.size() ||
        (mark ? content[mark] != '.' && content[mark] != ')'
              : std::wstring_view(L"#>+-*_~`").find(content[0]) == content.npos))
        return;
    // Let the parser distinguish a rule from inline emphasis, and a fence
    // from ordinary code spans. Escape only a newly exposed block marker.
    bool block = false;
    auto bytes = toUtf8(content);
    MD_PARSER parser{};
    parser.flags = MD_DIALECT_GITHUB;
    parser.enter_block = [](MD_BLOCKTYPE type, void *, void *data) {
        if (type != MD_BLOCK_DOC && type != MD_BLOCK_P)
            *static_cast<bool *>(data) = true;
        return 0;
    };
    parser.leave_block = [](MD_BLOCKTYPE, void *, void *) { return 0; };
    parser.enter_span = parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
    parser.text = [](MD_TEXTTYPE, const char *, MD_SIZE, void *) { return 0; };
    md_parse(bytes.data(), (MD_SIZE)bytes.size(), &parser, &block);
    if (block)
        line.insert(indent + mark, 1, L'\\');
}
} // namespace
std::wstring markdownFileDestination(const std::filesystem::path &path) {
    std::wstring result;
    for (auto c : path.generic_wstring()) {
        if (c == L'%')
            result += L"%25";
        else if (c == L'&')
            result += L"%26";
        else if (c == L'#')
            result += L"%23";
        else if (c == L'?')
            result += L"%3F";
        else
            result += c;
    }
    return result;
}
std::wstring editText(std::wstring_view text) {
    if (text.find(L'\r') == text.npos)
        return std::wstring(text);
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r') {
            out += L'\n';
            if (i + 1 < text.size() && text[i + 1] == L'\n')
                ++i;
        } else
            out += text[i];
    }
    return out;
}
TextEdit insertMarkdown(std::wstring_view s, size_t start, size_t end, Insert kind, unsigned first,
                        unsigned second, std::wstring_view label, std::wstring_view destination) {
    start = std::min(start, s.size());
    end = std::clamp(end, start, s.size());
    TextEdit result{start, end - start};
    auto selected = std::wstring(s.substr(start, end - start));
    auto wrap = [&](std::wstring before, std::wstring after, std::wstring placeholder) {
        if (!selected.empty() && (kind == Insert::Bold || kind == Insert::Italic || kind == Insert::Strike)) {
            size_t left = 0, right = selected.size();
            while (left < right && iswspace(selected[left]))
                ++left;
            while (right > left && iswspace(selected[right - 1]))
                --right;
            if (left == right) {
                result.replacement = selected;
                result.selected = selected.size();
                return;
            }
            result.selection = left + before.size();
            if (selected.find(L'\n', left) < right) {
                // Emphasis delimiters cannot span independent Markdown blocks.
                for (size_t at = 0; at < selected.size();) {
                    size_t endLine = std::min(selected.find(L'\n', at), selected.size());
                    size_t begin = at, last = endLine;
                    while (begin < last && iswspace(selected[begin]))
                        ++begin;
                    while (last > begin && iswspace(selected[last - 1]))
                        --last;
                    result.replacement.append(selected, at, begin - at);
                    if (last > begin) {
                        result.replacement += before;
                        result.replacement.append(selected, begin, last - begin);
                        result.selected = result.replacement.size() - result.selection;
                        result.replacement += after;
                    }
                    at = std::min(endLine + 1, selected.size());
                    result.replacement.append(selected, last, at - last);
                }
                return;
            }
            result.selected = right - left;
            result.replacement = selected.substr(0, left) + before + selected.substr(left, right - left) +
                                 after + selected.substr(right);
            return;
        }
        if (selected.empty())
            selected = std::move(placeholder);
        result.selection = before.size();
        result.selected = selected.size();
        result.replacement = before + selected + after;
    };
    auto block = [&](std::wstring body) {
        std::wstring before, after;
        if (start && s[start - 1] != L'\n')
            before = L"\n\n";
        else if (start > 1 && s[start - 2] != L'\n')
            before = L"\n";
        if (end < s.size() && s[end] != L'\n')
            after = L"\n\n";
        else if (end + 1 < s.size() && s[end + 1] != L'\n')
            after = L"\n";
        result.selection += before.size();
        result.replacement = before + body + after;
    };
    switch (kind) {
    case Insert::Bold:
        wrap(L"**", L"**", L"bold text");
        break;
    case Insert::Italic:
        wrap(L"*", L"*", L"italic text");
        break;
    case Insert::Underline:
        wrap(L"<u>", L"</u>", L"underlined text");
        break;
    case Insert::Strike:
        wrap(L"~~", L"~~", L"text");
        break;
    case Insert::InlineCode: {
        size_t longest = 0, run = 0;
        for (auto c : selected) {
            run = c == L'`' ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        std::wstring fence(longest + 1, L'`');
        bool pad = !selected.empty() && (selected.front() == L'`' || selected.back() == L'`' ||
                                         (selected.front() == L' ' && selected.back() == L' ' &&
                                          selected.find_first_not_of(L' ') != selected.npos));
        wrap(fence + (pad ? L" " : L""), (pad ? L" " : L"") + fence, L"code");
        break;
    }
    case Insert::Link:
    case Insert::Image: {
        std::wstring escapedLabel, escapedDestination;
        auto title = label.empty() && kind == Insert::Link ? (selected.empty() ? L"text" : selected)
                                                           : std::wstring(label);
        for (auto c : editText(title)) {
            if (c == L'\n') {
                escapedLabel += L"&#10;";
                continue;
            }
            if (std::wstring_view(L"[]\\&<>*_`~").find(c) != std::wstring_view::npos)
                escapedLabel += L'\\';
            escapedLabel += c;
        }
        for (auto c : destination) {
            if (c == L'&')
                escapedDestination += L"&amp;";
            else if (c == L' ')
                escapedDestination += L"%20";
            else if (c == L'<')
                escapedDestination += L"%3C";
            else if (c == L'>')
                escapedDestination += L"%3E";
            else if (c == L'\n' || c == L'\r')
                continue;
            else
                escapedDestination += c == L'\\' ? L'/' : c;
        }
        result.replacement =
            (kind == Insert::Image ? L"![" : L"[") + escapedLabel + L"](<" + escapedDestination + L">)";
        result.selection = kind == Insert::Image ? 2 : 1;
        result.selected = escapedLabel.size();
        break;
    }
    case Insert::Rule:
        block(L"---\n");
        break;
    case Insert::Table: {
        unsigned rows = std::clamp(first, 1u, 100u), columns = std::clamp(second, 1u, 256u);
        std::wstring table = L"|";
        for (unsigned c = 0; c < columns; ++c)
            table += L" Header " + std::to_wstring(c + 1) + L" |";
        table += L"\n|";
        for (unsigned c = 0; c < columns; ++c)
            table += L" --- |";
        for (unsigned r = 0; r < rows; ++r) {
            table += L"\n|";
            for (unsigned c = 0; c < columns; ++c)
                table += L" Cell |";
        }
        table += L'\n';
        result.selection = 2;
        result.selected = 8;
        block(std::move(table));
        break;
    }
    case Insert::Code: {
        size_t longest = 2, run = 0;
        for (auto c : selected) {
            run = c == L'`' ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        std::wstring fence(longest + 1, L'`');
        if (selected.empty())
            selected = L"code";
        result.selection = fence.size() + 1;
        result.selected = selected.size();
        block(fence + L"\n" + selected + (selected.back() == L'\n' ? L"" : L"\n") + fence + L"\n");
        break;
    }
    default: {
        auto left = start ? s.rfind(L'\n', start - 1) : s.npos;
        result.start = left == s.npos ? 0 : left + 1;
        auto right = s.find(L'\n', end > start && s[end - 1] == L'\n' ? end - 1 : end);
        if (right == s.npos)
            right = s.size();
        std::vector<std::pair<size_t, size_t>> underlines;
        std::vector<size_t> setextStarts;
        std::unordered_map<size_t, size_t> atxMarkers;
        if (kind == Insert::Heading) {
            struct Headings {
                std::string bytes;
                size_t earliest = 0, latest = 0;
                struct Span {
                    size_t begin, end;
                    unsigned level;
                };
                std::vector<Span> spans;
                std::exception_ptr error;
            } headings{toUtf8(s)};
            auto prefixBytes = [&](size_t n) {
                return n ? (size_t)WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)n, nullptr, 0, nullptr,
                                                       nullptr)
                         : 0;
            };
            // A selection may begin on the underline of a Setext heading.
            if (result.start > 1)
                headings.earliest = prefixBytes(s.rfind(L'\n', result.start - 2) + 1);
            headings.latest = right == s.size() ? headings.bytes.size() : prefixBytes(right);
            MD_PARSER parser{};
            parser.flags = MD_DIALECT_GITHUB;
            parser.enter_block = [](MD_BLOCKTYPE type, void *detail, void *data) {
                auto &state = *(Headings *)data;
                if (type == MD_BLOCK_H) {
                    auto &heading = *(MD_BLOCK_H_DETAIL *)detail;
                    if (heading.source_end < state.earliest || heading.source_begin > state.latest)
                        return 0;
                    try {
                        state.spans.push_back({heading.source_begin, heading.source_end,
                                               heading.is_setext ? 0u : heading.level});
                    } catch (...) {
                        state.error = std::current_exception();
                        return 1;
                    }
                }
                return 0;
            };
            parser.leave_block = [](MD_BLOCKTYPE, void *, void *) { return 0; };
            parser.enter_span = parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
            parser.text = [](MD_TEXTTYPE, const char *, MD_SIZE, void *) { return 0; };
            auto parsed = md_parse(headings.bytes.data(), (MD_SIZE)headings.bytes.size(), &parser, &headings);
            if (headings.error)
                std::rethrow_exception(headings.error);
            if (parsed)
                throw std::runtime_error("Could not locate headings in this document.");
            std::sort(headings.spans.begin(), headings.spans.end(),
                      [](auto &a, auto &b) { return a.begin < b.begin; });
            size_t byte = 0, units = 0;
            auto position = [&](size_t offset) {
                if (offset > byte)
                    units += MultiByteToWideChar(CP_UTF8, 0, headings.bytes.data() + byte,
                                                 (int)(offset - byte), nullptr, 0);
                byte = offset;
                return units;
            };
            size_t skipped = 0;
            for (auto [begin, last, level] : headings.spans) {
                auto line = begin ? headings.bytes.rfind('\n', begin - 1) : std::string::npos;
                auto headingStart = position(line == std::string::npos ? 0 : line + 1);
                if (headingStart > right)
                    break;
                if (level) {
                    if (headingStart >= result.start) {
                        auto marker = begin;
                        while (marker &&
                               (headings.bytes[marker - 1] == ' ' || headings.bytes[marker - 1] == '\t'))
                            --marker;
                        if (marker >= level)
                            atxMarkers.emplace(headingStart - skipped,
                                               position(marker - level) - headingStart);
                    }
                    continue;
                }
                auto newline = headings.bytes.find('\n', last);
                if (newline == std::string::npos)
                    continue;
                auto underlineStart = position(newline);
                auto tail = headings.bytes.find('\n', newline + 1);
                auto underlineEnd = position(tail == std::string::npos ? headings.bytes.size() : tail);
                if (headingStart <= right && underlineEnd >= result.start) {
                    result.start = std::min(result.start, headingStart);
                    right = std::max(right, underlineEnd);
                    setextStarts.push_back(headingStart - skipped);
                    skipped += underlineEnd - underlineStart;
                    underlines.emplace_back(underlineStart, underlineEnd);
                }
            }
        }
        result.length = right - result.start;
        std::wstring lines(s.substr(result.start, result.length));
        std::vector<size_t> setextEnds;
        size_t removed = 0;
        for (auto [begin, underlineEnd] : underlines) {
            setextEnds.push_back(begin - result.start - removed);
            removed += underlineEnd - begin;
        }
        for (auto it = underlines.rbegin(); it != underlines.rend(); ++it)
            lines.erase(it->first - result.start, it->second - it->first);
        if (lines.empty() && (kind != Insert::Heading || first))
            lines = kind == Insert::Heading ? L"Heading" : L"item";
        size_t at = 0;
        unsigned number = 1;
        while (at <= lines.size()) {
            auto next = lines.find(L'\n', at);
            if (next == lines.npos)
                next = lines.size();
            auto line = lines.substr(at, next - at);
            // Setext headings can span several source lines. ATX headings cannot.
            if (first && kind == Insert::Heading) {
                auto i = std::lower_bound(setextStarts.begin(), setextStarts.end(), result.start + at);
                if (i != setextStarts.end() && *i == result.start + at) {
                    size_t last = setextEnds[i - setextStarts.begin()];
                    while (next < last) {
                        auto begin = next + 1;
                        next = std::min(last, lines.find(L'\n', begin));
                        auto part = std::wstring_view(lines).substr(begin, next - begin);
                        auto content = part.find_first_not_of(L" \t>");
                        while (!line.empty() && (line.back() == L' ' || line.back() == L'\t'))
                            line.pop_back();
                        if (content != part.npos)
                            line += L" " + std::wstring(part.substr(content));
                    }
                }
            }
            std::wstring prefix;
            size_t indent = 0;
            bool removedHeading = false;
            if (kind == Insert::Heading) {
                while (indent < line.size() && indent < 3 && line[indent] == L' ')
                    ++indent;
                size_t column = indent;
                while (indent < line.size() && line[indent] == L'>') {
                    ++indent;
                    ++column;
                    size_t padding = 0;
                    if (indent < line.size() && line[indent] == L' ') {
                        ++indent;
                        ++column;
                    } else if (indent < line.size() && line[indent] == L'\t') {
                        auto width = 4 - column % 4;
                        ++indent;
                        column += width;
                        padding = width - 1;
                    }
                    while (indent < line.size() && (line[indent] == L' ' || line[indent] == L'\t')) {
                        size_t width = line[indent] == L'\t' ? 4 - column % 4 : 1;
                        if (padding + width > 3)
                            break;
                        padding += width;
                        column += width;
                        ++indent;
                    }
                }
                auto marker = atxMarkers.find(result.start + at);
                if (marker != atxMarkers.end())
                    indent = marker->second;
                else if (first)
                    indent = listContent(line, indent);
                size_t n = indent;
                while (n < line.size() && line[n] == L'#')
                    ++n;
                if (marker != atxMarkers.end() && n > indent && n - indent <= 6 &&
                    (n == line.size() || line[n] == L' ' || line[n] == L'\t')) {
                    removedHeading = true;
                    auto tail = line.find_last_not_of(L" \t");
                    if (tail != line.npos && line[tail] == L'#') {
                        auto hashes = tail;
                        while (hashes && line[hashes - 1] == L'#')
                            --hashes;
                        if (hashes >= n && hashes &&
                            (line[hashes - 1] == L' ' || line[hashes - 1] == L'\t')) {
                            while (hashes > n && (line[hashes - 1] == L' ' || line[hashes - 1] == L'\t'))
                                --hashes;
                            line.erase(hashes);
                        }
                    }
                    while (n < line.size() && (line[n] == L' ' || line[n] == L'\t'))
                        ++n;
                    line.erase(indent, n - indent);
                }
                if (first && ((at == 0 && next == lines.size()) ||
                              line.find_first_not_of(L" \t", indent) != line.npos || removedHeading)) {
                    prefix = std::wstring(std::min(first, 6u), L'#') + L" ";
                    // Hashes which were visible text would become the ATX closing delimiter.
                    auto tail = line.find_last_not_of(L" \t");
                    if (tail != line.npos && tail >= indent && line[tail] == L'#') {
                        while (tail > indent && line[tail - 1] == L'#')
                            --tail;
                        if (tail == indent || line[tail - 1] == L' ' || line[tail - 1] == L'\t')
                            line.insert(tail, 1, L'\\');
                    }
                } else if (!first && removedHeading)
                    protectParagraph(line, indent);
            } else if (kind == Insert::Bullet)
                prefix = L"- ";
            else if (kind == Insert::Numbered)
                prefix = std::to_wstring(number++) + L". ";
            else if (kind == Insert::Task)
                prefix = L"- [ ] ";
            else if (kind == Insert::Quote)
                prefix = L"> ";
            if (result.replacement.empty())
                result.selection = indent + prefix.size();
            line.insert(indent, prefix);
            result.replacement += line;
            if (kind == Insert::Heading && !first &&
                (removedHeading || std::binary_search(setextEnds.begin(), setextEnds.end(), next))) {
                auto remainder = next < lines.size() ? std::wstring_view(lines).substr(next + 1)
                                 : right < s.size()  ? s.substr(right + 1)
                                                     : std::wstring_view{};
                auto following = remainder.substr(0, remainder.find(L'\n'));
                auto marker = following.find_first_not_of(L" \t>");
                if (marker != following.npos && (following[marker] == L'-' || following[marker] == L'=')) {
                    // Test the actual two-line syntax: spaced rules and other
                    // blocks need no extra blank line, but Setext underlines do.
                    auto bytes = toUtf8(line + L"\n" + std::wstring(following));
                    bool setext = false;
                    MD_PARSER parser{};
                    parser.flags = MD_DIALECT_GITHUB;
                    parser.enter_block = [](MD_BLOCKTYPE type, void *detail, void *data) {
                        if (type == MD_BLOCK_H && ((MD_BLOCK_H_DETAIL *)detail)->is_setext)
                            *(bool *)data = true;
                        return 0;
                    };
                    parser.leave_block = [](MD_BLOCKTYPE, void *, void *) { return 0; };
                    parser.enter_span = parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
                    parser.text = [](MD_TEXTTYPE, const char *, MD_SIZE, void *) { return 0; };
                    md_parse(bytes.data(), (MD_SIZE)bytes.size(), &parser, &setext);
                    if (setext) {
                        auto padding = line.substr(0, indent);
                        for (auto &c : padding)
                            if (c != L'>' && c != L'\t')
                                c = L' ';
                        result.replacement += L"\n" + padding;
                    }
                }
            }
            if (next == lines.size())
                break;
            result.replacement += L'\n';
            at = next + 1;
        }
        result.selected = start == end ? result.replacement.size() - result.selection : 0;
        break;
    }
    }
    return result;
}
FileBaseline readBaseline(const std::filesystem::path &path) {
    if (path.empty())
        return {};
    FileBaseline result;
    result.bytes = readFileBytes(path, result.stamp, nullptr, true);
    result.exists = !result.stamp.missing();
    return result;
}
namespace {
struct Line {
    std::wstring_view text, ending;
};
Line takeLine(std::wstring_view &text) {
    auto end = text.find_first_of(L"\r\n");
    if (end == text.npos)
        return {std::exchange(text, {}), {}};
    auto next = end + 1;
    if (text[end] == L'\r' && next < text.size() && text[next] == L'\n')
        ++next;
    Line line{text.substr(0, end), text.substr(end, next - end)};
    text.remove_prefix(next);
    return line;
}
std::wstring restoreEndings(std::wstring_view text, std::wstring_view original) {
    LineEndings endings(original);
    auto fallback = endings.preferred();
    if (!endings.mixed()) {
        // The normal case needs no per-line allocations, hash table, or second
        // decoding of the disk snapshot. Treat CRLF as a single input break.
        if (fallback == L"\n")
            return editText(text);
        std::wstring out;
        out.reserve(text.size() + (fallback.size() == 2 ? std::count(text.begin(), text.end(), L'\n') : 0));
        while (!text.empty()) {
            auto line = takeLine(text);
            out.append(line.text);
            if (!line.ending.empty())
                out.append(fallback);
        }
        return out;
    }
    // Isolate the unchanged suffix before matching duplicate lines. A new
    // line equal to one further down must not consume its original ending.
    auto last = [](std::wstring_view value) {
        size_t end = value.size();
        if (end && value[end - 1] == L'\n')
            --end;
        if (end && value[end - 1] == L'\r')
            --end;
        auto start = end ? value.find_last_of(L"\r\n", end - 1) + 1 : 0;
        return Line{value.substr(start, end - start), value.substr(end)};
    };
    auto before = original;
    while (!text.empty() && !original.empty()) {
        auto a = last(text), b = last(original);
        if (a.text != b.text || a.ending.empty() != b.ending.empty())
            break;
        original.remove_suffix(b.text.size() + b.ending.size());
        text.remove_suffix(a.text.size() + a.ending.size());
    }
    auto suffix = before.substr(original.size());
    std::wstring out;
    out.reserve(text.size() + endings.crlf + suffix.size());
    auto breaks = [](LineEndings e) { return e.crlf + e.cr + e.lf; };
    if (breaks(LineEndings(text)) == breaks(LineEndings(original))) {
        // Edits within a line do not edit the line break itself.
        while (!text.empty()) {
            auto line = takeLine(text), old = takeLine(original);
            out.append(line.text);
            if (!line.ending.empty())
                out.append(old.ending.empty() ? fallback : old.ending);
        }
        out.append(suffix);
        return out;
    }
    // Match the remaining unchanged lines in source order.
    struct Match {
        size_t ordinal;
        std::wstring_view ending;
    };
    std::unordered_map<std::wstring_view, std::vector<Match>> matches;
    size_t ordinal = 0;
    while (!original.empty()) {
        auto line = takeLine(original);
        matches[line.text].push_back({ordinal++, line.ending});
    }
    size_t cursor = 0;
    while (!text.empty()) {
        auto line = takeLine(text);
        out += line.text;
        if (line.ending.empty())
            break;
        auto found = matches.find(line.text);
        auto ending = fallback;
        if (found != matches.end()) {
            auto &candidates = found->second;
            auto at = std::lower_bound(candidates.begin(), candidates.end(), cursor,
                                       [](const Match &m, size_t i) { return m.ordinal < i; });
            if (at != candidates.end()) {
                if (!at->ending.empty())
                    ending = at->ending;
                cursor = at->ordinal + 1;
            }
        }
        out += ending;
    }
    out.append(suffix);
    return out;
}
// Serialize the final compare-and-replace across local editor windows. Use
// the file identity so spelling differences and hard links share a gate.
// A new file uses non-replacing MoveFileEx, which already prevents races.
class SaveGate {
    HANDLE mutex = nullptr;

  public:
    explicit SaveGate(const FileBaseline &expected) {
        if (!expected.exists)
            return;
        auto name = L"Local\\Voltura.Markdown.Save." + std::to_wstring(expected.stamp.volume) + L"." +
                    std::to_wstring(expected.stamp.fileId);
        mutex = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!mutex)
            throw std::runtime_error("Could not coordinate this save with other windows.");
        DWORD status = WaitForSingleObject(mutex, 5000);
        if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED) {
            CloseHandle(mutex);
            throw std::runtime_error("Another window is still saving this file. Please retry.");
        }
    }
    SaveGate(const SaveGate &) = delete;
    SaveGate &operator=(const SaveGate &) = delete;
    ~SaveGate() {
        if (mutex) {
            ReleaseMutex(mutex);
            CloseHandle(mutex);
        }
    }
};

class DestinationCheck {
    HANDLE file = INVALID_HANDLE_VALUE;

  public:
    DestinationCheck() = default;
    DestinationCheck(const DestinationCheck &) = delete;
    DestinationCheck &operator=(const DestinationCheck &) = delete;
    ~DestinationCheck() {
        if (file != INVALID_HANDLE_VALUE)
            CloseHandle(file);
    }

    // Hold off in-place writers until the replacement finishes. Windows
    // requires delete sharing for renames. Check identity again after reading.
    bool matches(const std::filesystem::path &path, const FileBaseline &expected) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                return !expected.exists;
            throw std::runtime_error(
                "Could not verify the destination. Check its permissions and open files.");
        }
        auto stamp = fileStamp(file);
        if (stamp.error || !expected.exists || !expected.stamp.sameVersion(stamp) ||
            stamp.size != expected.bytes.size())
            return false;
        // A metadata-only change is harmless after a complete byte comparison.
        std::array<char, 64 * 1024> buffer;
        for (size_t at = 0; at < expected.bytes.size();) {
            DWORD n = (DWORD)std::min(buffer.size(), expected.bytes.size() - at), count = 0;
            if (!ReadFile(file, buffer.data(), n, &count, nullptr) || count != n)
                throw std::runtime_error("Could not verify the whole destination before saving.");
            if (memcmp(expected.bytes.data() + at, buffer.data(), n) != 0)
                return false;
            at += n;
        }
        return fileStamp(path) == stamp;
    }
};
} // namespace
SaveResult saveDraft(const std::filesystem::path &path, std::wstring_view text, const FileBaseline &expected,
                     const FileBaseline &original, bool utf8) {
    SaveResult result;
    std::filesystem::path temporary;
    bool ownsTemporary = false;
    HANDLE file = INVALID_HANDLE_VALUE;
    try {
        auto changed = [&](DestinationCheck &check) {
            if (check.matches(path, expected))
                return false;
            // Offer an overwrite only after the competing version has been
            // read successfully. A failed read cannot stand in for consent.
            result.baseline = readBaseline(path);
            result.status = SaveResult::Conflict;
            return true;
        };
        {
            DestinationCheck initial;
            if (changed(initial))
                return result;
        }
        std::wstring encoding;
        auto originalText = decode(original.bytes, &encoding);
        bool unchanged = original.exists &&
                         (originalText == text ||
                          (originalText.find(L'\r') != originalText.npos && editText(originalText) == text));
        auto source = unchanged ? std::move(originalText) : restoreEndings(text, originalText);
        std::string bytes;
        if (unchanged && !utf8)
            bytes = original.bytes;
        else if (!utf8 && encoding.starts_with(L"UTF-16")) {
            bool le = encoding == L"UTF-16 LE";
            bytes = le ? "\xff\xfe" : "\xfe\xff";
            for (size_t i = 0; i < source.size(); ++i) {
                auto c = source[i];
                if ((IS_HIGH_SURROGATE(c) && (i + 1 == source.size() || !IS_LOW_SURROGATE(source[i + 1]))) ||
                    (IS_LOW_SURROGATE(c) && (!i || !IS_HIGH_SURROGATE(source[i - 1]))))
                    throw std::runtime_error("The draft contains an incomplete Unicode character.");
                bytes += (char)(le ? c & 255 : c >> 8);
                bytes += (char)(le ? c >> 8 : c & 255);
            }
        } else if (!utf8 && encoding == L"Windows ANSI fallback") {
            BOOL substituted = FALSE;
            int count = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, source.data(), (int)source.size(),
                                            nullptr, 0, nullptr, &substituted);
            bytes.resize(count);
            if (count)
                WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, source.data(), (int)source.size(),
                                    bytes.data(), count, nullptr, &substituted);
            if (substituted || (!source.empty() && !count)) {
                result.status = SaveResult::NeedsUtf8;
                return result;
            }
        } else {
            // A literal initial U+FEFF would otherwise be consumed as the signature on reload.
            if ((!utf8 && original.bytes.starts_with("\xef\xbb\xbf")) || source.starts_with(L'\ufeff'))
                bytes = "\xef\xbb\xbf";
            if (!source.empty()) {
                auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, source.data(),
                                                 (int)source.size(), nullptr, 0, nullptr, nullptr);
                if (!count)
                    throw std::runtime_error("The draft contains an incomplete Unicode character.");
                size_t prefix = bytes.size();
                bytes.resize(prefix + count);
                if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, source.data(), (int)source.size(),
                                        bytes.data() + prefix, count, nullptr, nullptr) != count)
                    throw std::runtime_error("Could not encode the complete draft as UTF-8.");
            }
        }
        // Prepare the result before the atomic replacement. There must be no
        // fallible conversion or allocation between publication and success.
        result.encoding = utf8 ? L"UTF-8" : std::move(encoding);
        if (!utf8 && result.encoding == L"Windows ANSI fallback" && !unchanged) {
            // Some ANSI byte sequences are also valid UTF-8. Reopening must
            // produce the same characters the user sees, or offer conversion.
            auto roundTrip = decode(bytes, &result.encoding);
            if (roundTrip != source) {
                result.status = SaveResult::NeedsUtf8;
                return result;
            }
        }
        result.sourceBuffer = std::make_shared<const std::wstring>(std::move(source));
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            temporary = path.parent_path() /
                        (L".vmd-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                         std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt) + L".tmp");
            file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                ownsTemporary = true;
                break;
            }
            if (GetLastError() != ERROR_FILE_EXISTS)
                throw std::runtime_error("Could not create a temporary save file.");
        }
        if (file == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Could not create a temporary save file.");
        size_t at = 0;
        while (at < bytes.size()) {
            DWORD written = 0, count = (DWORD)std::min<size_t>(bytes.size() - at, 1024 * 1024);
            if (!WriteFile(file, bytes.data() + at, count, &written, nullptr) || written != count)
                throw std::runtime_error("Could not write the complete file.");
            at += written;
        }
        if (!FlushFileBuffers(file))
            throw std::runtime_error("Could not flush the saved file.");
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        result.stamp = fileStamp(temporary);
        if (result.stamp.error)
            throw std::runtime_error("Could not verify the temporary file.");
        SaveGate gate(expected);
        DestinationCheck finalCheck;
        if (!changed(finalCheck)) {
            BOOL replaced = expected.exists
                                ? ReplaceFileW(path.c_str(), temporary.c_str(), nullptr, 0, nullptr, nullptr)
                                : MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
            if (!replaced)
                throw std::runtime_error("Windows could not replace the destination. Check its permissions "
                                         "and whether another app has locked it.");
            result.status = SaveResult::Saved;
            ownsTemporary = false;
            // Atomic rename updates NTFS ChangeTime. Accept it only for the
            // file we just wrote, so an immediate replacement stays visible.
            auto installed = fileStamp(path);
            if (installed.sameVersion(result.stamp))
                result.stamp = installed;
            result.baseline = {std::move(bytes), true, result.stamp};
        }
    } catch (const std::exception &e) {
        result.error = fromUtf8(e.what());
    }
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    if (ownsTemporary)
        DeleteFileW(temporary.c_str());
    return result;
}

} // namespace vm
