#include "editor-tools.h"
#include "md4c.h"
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <functional>
#include <map>
#include <shlwapi.h>
#include <sstream>
#include <stdexcept>

namespace vm {
namespace {
std::wstring_view trim(std::wstring_view s) {
    while (!s.empty() && iswspace(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && iswspace(s.back()))
        s.remove_suffix(1);
    return s;
}
} // namespace
std::optional<TextEdit> continueMarkdown(std::wstring_view line, size_t caret) {
    caret = std::min(caret, line.size());
    auto prefix = line.substr(0, caret);
    size_t p = 0;
    while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
        ++p;
    size_t indent = p;
    while (p < prefix.size() && prefix[p] == '>') {
        ++p;
        while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
            ++p;
    }
    size_t quote = p;
    if (caret == line.size() && p < prefix.size() &&
        (prefix[p] == '*' || prefix[p] == '-' || prefix[p] == '_')) {
        auto mark = prefix[p];
        size_t count = 0, end = p;
        for (; end < prefix.size(); ++end) {
            if (prefix[end] == mark)
                ++count;
            else if (prefix[end] != ' ' && prefix[end] != '\t')
                break;
        }
        if (end == prefix.size() && count >= 3) {
            if (!quote)
                return {};
            auto next = L"\n" + std::wstring(prefix.substr(0, quote));
            return TextEdit{caret, 0, next, next.size(), 0};
        }
    }
    std::wstring marker;
    if (p + 1 < prefix.size() && (prefix[p] == '-' || prefix[p] == '+' || prefix[p] == '*') &&
        (prefix[p + 1] == ' ' || prefix[p + 1] == '\t')) {
        marker = std::wstring(prefix.substr(p, 2));
        p += 2;
        while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
            marker += prefix[p++];
    } else {
        size_t digits = p;
        while (p < prefix.size() && prefix[p] >= '0' && prefix[p] <= '9')
            ++p;
        if (p > digits && p - digits <= 9 && p + 1 < prefix.size() &&
            (prefix[p] == '.' || prefix[p] == ')') && (prefix[p + 1] == ' ' || prefix[p + 1] == '\t')) {
            auto number = std::stoul(std::wstring(prefix.substr(digits, p - digits)));
            marker = std::to_wstring(std::min(number + 1, 999999999ul)) + prefix[p] + prefix[p + 1];
            p += 2;
            while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
                marker += prefix[p++];
        } else
            p = quote;
    }
    if (!marker.empty() && p + 3 < prefix.size() && prefix[p] == '[' &&
        (prefix[p + 1] == ' ' || prefix[p + 1] == 'x' || prefix[p + 1] == 'X') && prefix[p + 2] == ']' &&
        (prefix[p + 3] == ' ' || prefix[p + 3] == '\t')) {
        marker += L"[ ]";
        p += 3;
        while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
            marker += prefix[p++];
    }
    if (marker.empty() && quote == indent && !indent)
        return {};
    if (p > indent && trim(prefix.substr(p)).empty() && caret == line.size()) {
        auto remove = marker.empty() ? indent : quote;
        return TextEdit{remove, caret - remove, L"", 0, 0};
    }
    std::wstring next = L"\n" + std::wstring(prefix.substr(0, quote)) + marker;
    return TextEdit{caret, 0, next, next.size(), 0};
}
TextEdit indentMarkdown(std::wstring_view s, size_t start, size_t end, bool outdent) {
    start = std::min(start, s.size());
    end = std::clamp(end, start, s.size());
    size_t left = start ? s.rfind(L'\n', start - 1) : s.npos;
    left = left == s.npos ? 0 : left + 1;
    size_t right = s.find(L'\n', end > start && s[end - 1] == '\n' ? end - 1 : end);
    if (right == s.npos)
        right = s.size();
    TextEdit edit{left, right - left};
    for (size_t at = left; at <= right;) {
        size_t e = s.find(L'\n', at);
        if (e == s.npos || e > right)
            e = right;
        auto line = s.substr(at, e - at);
        if (outdent) {
            size_t n = 0;
            while (n < line.size() && n < 4 && line[n] == ' ')
                ++n;
            if (n < 4 && n < line.size() && line[n] == '\t')
                ++n;
            edit.replacement += line.substr(n);
        } else
            edit.replacement += L"    " + std::wstring(line);
        if (e == right)
            break;
        edit.replacement += L'\n';
        at = e + 1;
    }
    edit.selected = edit.replacement.size();
    return edit;
}
std::optional<TextEdit> editTable(std::wstring_view s, size_t caret, TableAction action) {
    caret = std::min(caret, s.size());
    size_t start = caret ? s.rfind(L'\n', caret - 1) : s.npos;
    start = start == s.npos ? 0 : start + 1;
    FenceState fence;
    for (size_t at = 0; at < start;) {
        auto end = s.find(L'\n', at);
        if (end == s.npos)
            break;
        fence = scanFenceLine(s.substr(at, end - at), fence);
        at = end + 1;
    }
    auto lineAt = [&](size_t at) {
        auto e = s.find(L'\n', at);
        return s.substr(at, (e == s.npos ? s.size() : e) - at);
    };
    auto boundary = [&](std::wstring_view line) {
        if (scanFenceLine(line, {}).marker)
            return true;
        auto leading = line.find_first_not_of(L" ");
        if (leading == line.npos || leading > 3)
            return false;
        line.remove_prefix(leading);
        auto hashes = line.find_first_not_of(L"#");
        return hashes >= 1 && hashes <= 6 &&
               (hashes == line.size() || line[hashes] == L' ' || line[hashes] == L'\t');
    };
    if (fence.marker && scanFenceLine(lineAt(start), fence).marker)
        return {};
    auto indentation = lineAt(start).find_first_not_of(L" ");
    if (indentation >= 4 || lineAt(start).substr(indentation).starts_with(L"\t"))
        return {};
    auto tableLine = [&](std::wstring_view line) {
        if (trim(line).empty() || boundary(line))
            return false;
        if (line.find('|') != line.npos)
            return true;
        // A table body may omit every separator: its first cell contains the
        // line, and remaining cells are empty. Do not cross other block syntax.
        auto bytes = "| A | B |\n| --- | --- |\n" + toUtf8(line);
        MD_PARSER parser{};
        parser.flags = MD_DIALECT_GITHUB;
        parser.enter_block = [](MD_BLOCKTYPE type, void *, void *) {
            return type != MD_BLOCK_DOC && type != MD_BLOCK_TABLE && type != MD_BLOCK_THEAD &&
                           type != MD_BLOCK_TBODY && type != MD_BLOCK_TR && type != MD_BLOCK_TH &&
                           type != MD_BLOCK_TD
                       ? 1
                       : 0;
        };
        parser.leave_block = [](MD_BLOCKTYPE, void *, void *) { return 0; };
        parser.enter_span = parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
        parser.text = [](MD_TEXTTYPE, const char *, MD_SIZE, void *) { return 0; };
        return md_parse(bytes.data(), (MD_SIZE)bytes.size(), &parser, nullptr) == 0;
    };
    if (!tableLine(lineAt(start)))
        return {};
    auto caretLine = start;
    while (start) {
        auto p = start > 1 ? s.rfind(L'\n', start - 2) : s.npos;
        p = p == s.npos ? 0 : p + 1;
        if (caretLine - p > 1024 * 1024)
            return {};
        if (!tableLine(lineAt(p)))
            break;
        start = p;
    }
    std::vector<std::vector<std::wstring>> rows;
    std::vector<size_t> rowStarts;
    size_t end = start, active = 0, column = 0;
    while (end < s.size() && tableLine(lineAt(end))) {
        if (end - start > 1024 * 1024 || rows.size() >= 10000 || lineAt(end).size() > 32768)
            return {};
        auto raw = lineAt(end), line = trim(raw);
        std::vector<std::wstring> cells;
        size_t rawOffset = (size_t)(line.data() - raw.data());
        if (!line.empty() && line.front() == '|') {
            line.remove_prefix(1);
            ++rawOffset;
        }
        std::vector<size_t> pipes;
        std::vector<std::pair<size_t, size_t>> protectedSpans;
        if (line.find_first_of(L"<[") != line.npos) {
            struct InlineSpans {
                std::string bytes;
                std::vector<std::pair<size_t, size_t>> spans;
                std::exception_ptr error;
                int add(const char *text, size_t size) {
                    try {
                        auto address = (uintptr_t)text, base = (uintptr_t)bytes.data();
                        if (!size || address < base + 2 || address > base + bytes.size() ||
                            size > base + bytes.size() - address)
                            return 0;
                        auto at = (size_t)(address - base);
                        spans.emplace_back(at, at + size);
                    } catch (...) {
                        error = std::current_exception();
                        return 1;
                    }
                    return 0;
                }
            } spans{"x " + toUtf8(line)};
            MD_PARSER parser{};
            // Force an inline context; table syntax is handled by the caller.
            parser.flags = (MD_DIALECT_GITHUB & ~MD_FLAG_TABLES) | MD_FLAG_NOHTMLBLOCKS;
            parser.enter_block = parser.leave_block = [](MD_BLOCKTYPE, void *, void *) { return 0; };
            parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
            parser.enter_span = [](MD_SPANTYPE type, void *detail, void *data) {
                auto &s = *(InlineSpans *)data;
                const MD_ATTRIBUTE *destination = nullptr, *title = nullptr;
                if (type == MD_SPAN_A) {
                    destination = &((MD_SPAN_A_DETAIL *)detail)->href;
                    title = &((MD_SPAN_A_DETAIL *)detail)->title;
                } else if (type == MD_SPAN_IMG) {
                    destination = &((MD_SPAN_IMG_DETAIL *)detail)->src;
                    title = &((MD_SPAN_IMG_DETAIL *)detail)->title;
                }
                return destination ? s.add(destination->raw_text, destination->raw_size) ||
                                         s.add(title->raw_text, title->raw_size)
                                   : 0;
            };
            parser.text = [](MD_TEXTTYPE type, const char *text, MD_SIZE size, void *data) {
                return type == MD_TEXT_HTML ? ((InlineSpans *)data)->add(text, size) : 0;
            };
            md_parse(spans.bytes.data(), (MD_SIZE)spans.bytes.size(), &parser, &spans);
            if (spans.error)
                std::rethrow_exception(spans.error);
            // Link attributes arrive before their label's HTML; convert in source order.
            std::sort(spans.spans.begin(), spans.spans.end());
            size_t byte = 0, units = 0;
            for (auto [spanStart, spanEnd] : spans.spans) {
                if (spanStart < byte)
                    continue;
                units += fromUtf8(std::string_view(spans.bytes).substr(byte, spanStart - byte)).size();
                auto length =
                    fromUtf8(std::string_view(spans.bytes).substr(spanStart, spanEnd - spanStart)).size();
                protectedSpans.emplace_back(units - 2, units - 2 + length);
                units += length;
                byte = spanEnd;
            }
        }
        size_t code = 0;
        size_t protectedSpan = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            while (protectedSpan < protectedSpans.size() && protectedSpans[protectedSpan].second <= i)
                ++protectedSpan;
            if (protectedSpan < protectedSpans.size() && protectedSpans[protectedSpan].first == i) {
                i = protectedSpans[protectedSpan].second - 1;
                continue;
            }
            if (line[i] == '\\' && !code) {
                ++i;
                continue;
            }
            if (line[i] == '`') {
                auto begin = i;
                while (i + 1 < line.size() && line[i + 1] == '`')
                    ++i;
                auto run = i - begin + 1;
                if (!code) {
                    for (size_t q = i + 1; q < line.size(); ++q) {
                        if (line[q] != '`')
                            continue;
                        auto closingBegin = q;
                        while (q + 1 < line.size() && line[q + 1] == '`')
                            ++q;
                        if (q - closingBegin + 1 == run) {
                            code = run;
                            break;
                        }
                    }
                } else if (code == run)
                    code = 0;
                continue;
            }
            if (line[i] == '|' && !code)
                pipes.push_back(i);
        }
        size_t a = 0;
        for (auto pipe : pipes) {
            cells.emplace_back(trim(line.substr(a, pipe - a)));
            a = pipe + 1;
        }
        if (a < line.size() || pipes.empty())
            cells.emplace_back(trim(line.substr(a)));
        if (caret >= end && caret <= end + lineAt(end).size()) {
            active = rows.size();
            column = 0;
            for (auto pipe : pipes)
                if (end + rawOffset + pipe < caret && pipe + 1 < line.size())
                    ++column;
        }
        rowStarts.push_back(end);
        rows.push_back(std::move(cells));
        end += lineAt(end).size();
        if (end < s.size())
            ++end;
        else
            break;
    }
    if ((caret >= end && end < s.size()) || rows.size() < 2 || rows[0].empty())
        return {};
    auto delimiter = [&](const std::vector<std::wstring> &row) {
        return std::all_of(row.begin(), row.end(), [&](const std::wstring &cell) {
            auto t = trim(cell);
            if (!t.empty() && t.front() == ':')
                t.remove_prefix(1);
            if (!t.empty() && t.back() == ':')
                t.remove_suffix(1);
            return !t.empty() && t.find_first_not_of('-') == t.npos;
        });
    };
    size_t header = 0;
    while (header + 1 < rows.size() &&
           (rows[header].size() != rows[header + 1].size() || !delimiter(rows[header + 1])))
        ++header;
    if (header + 1 == rows.size() || active < header)
        return {};
    if (header) {
        start = rowStarts[header];
        active -= header;
        rows.erase(rows.begin(), rows.begin() + header);
    }
    size_t cols = rows[0].size();
    if (cols > 256 || rows.size() > 10000)
        return {};
    for (auto &row : rows) {
        if (row.size() > cols)
            return {};
        row.resize(cols);
    }
    column = std::min(column, cols - 1);
    switch (action) {
    case TableAction::AddRow:
        rows.insert(rows.begin() + std::max<size_t>(2, active + 1), std::vector<std::wstring>(cols, L"Cell"));
        break;
    case TableAction::DeleteRow:
        if (active < 2)
            return {};
        rows.erase(rows.begin() + active);
        break;
    case TableAction::AddColumn:
        if (cols == 256)
            return {};
        for (size_t i = 0; i < rows.size(); ++i)
            rows[i].insert(rows[i].begin() + column + 1, i == 1 ? L"---" : L"Cell");
        break;
    case TableAction::DeleteColumn:
        if (cols == 1)
            return {};
        for (auto &row : rows)
            row.erase(row.begin() + column);
        break;
    default:
        rows[1][column] = action == TableAction::Left     ? L":---"
                          : action == TableAction::Center ? L":---:"
                                                          : L"---:";
    }
    TextEdit edit{start, end - start};
    auto headerLine = lineAt(start);
    auto indent = headerLine.substr(0, headerLine.find_first_not_of(L" \t"));
    for (auto &row : rows) {
        edit.replacement += std::wstring(indent) + L"|";
        for (auto &cell : row)
            edit.replacement += L" " + cell + L" |";
        edit.replacement += L'\n';
    }
    if (end == s.size() && !s.ends_with(L"\n"))
        edit.replacement.pop_back();
    edit.selection = std::min(caret - start, edit.replacement.size());
    return edit;
}
FenceState scanFenceLine(std::wstring_view line, FenceState state) {
    // Container indentation uses four-column tab stops. Normalize only the
    // structural prefix; tabs in code or info strings need no copy.
    auto prefixEnd = line.find_first_not_of(L" \t>+-*0123456789.)");
    auto prefix = line.substr(0, prefixEnd);
    if (prefix.find(L'\t') != prefix.npos) {
        std::wstring expanded;
        for (auto c : prefix) {
            if (c == L'\t')
                expanded.append(4 - expanded.size() % 4, L' ');
            else
                expanded += c;
        }
        expanded += line.substr(prefix.size());
        return scanFenceLine(expanded, state);
    }
    auto raw = line;
    unsigned quotes = 0, indent = 0;
    if (state.marker) {
        // Closing delimiters may shed only the containers of their opening delimiter.
        for (unsigned q = 0; q < state.quotes; ++q) {
            auto n = line.find_first_not_of(L" ");
            if (n == line.npos)
                return state;
            if (n > 3 || line[n] != '>')
                return scanFenceLine(raw, {});
            line.remove_prefix(n + 1);
            if (!line.empty() && line.front() == ' ')
                line.remove_prefix(1);
        }
        if (state.indent) {
            auto n = line.find_first_not_of(L" ");
            if (n == line.npos)
                return state;
            if (n < state.indent)
                return scanFenceLine(raw, {});
            line.remove_prefix(state.indent);
        }
    } else {
        for (;;) {
            auto n = line.find_first_not_of(L" ");
            if (n == line.npos)
                return {};
            if (n > 3)
                break;
            if (line[n] != '>')
                break;
            ++quotes;
            line.remove_prefix(n + 1);
            if (!line.empty() && line.front() == ' ')
                line.remove_prefix(1);
        }
        auto n = line.find_first_not_of(L" ");
        if (n == line.npos || n > 3)
            return {};
        line.remove_prefix(n);
        size_t marker = 0;
        if (line.size() > 2 && (line[0] == '-' || line[0] == '+' || line[0] == '*') && line[1] == ' ')
            marker = 2;
        else {
            size_t digits = 0;
            while (digits < line.size() && iswdigit(line[digits]))
                ++digits;
            if (digits && digits <= 9 && digits + 1 < line.size() &&
                (line[digits] == '.' || line[digits] == ')') && line[digits + 1] == ' ')
                marker = digits + 2;
        }
        if (marker) {
            line.remove_prefix(marker);
            indent = (unsigned)(n + marker);
        }
    }
    auto leading = line.find_first_not_of(L" ");
    if (leading == line.npos || leading > 3)
        return state;
    if (!state.marker && indent)
        indent += (unsigned)leading;
    line.remove_prefix(leading);
    if (line.front() != '`' && line.front() != '~')
        return state;
    size_t n = 0;
    while (n < line.size() && line[n] == line.front())
        ++n;
    if (n < 3)
        return state;
    if (!state.marker) {
        if (line.front() == '`' && line.substr(n).find('`') != line.npos)
            return {};
        return {line.front(), n, quotes, indent};
    }
    if (state.marker == line.front() && n >= state.length &&
        line.substr(n).find_first_not_of(L" \t\r") == line.npos)
        return {};
    return state;
}
std::vector<FencePoint> sourceFences(std::wstring_view source, const std::atomic_bool *cancel) {
    std::vector<FencePoint> result{{0, {}}};
    FenceState state;
    for (size_t at = 0; at < source.size();) {
        if (cancel && cancel->load())
            return {};
        auto end = source.find(L'\n', at);
        if (end == source.npos)
            end = source.size();
        auto next = scanFenceLine(source.substr(at, end - at), state);
        if (next != state) {
            auto opening = scanFenceLine(source.substr(at, end - at), {});
            bool implicitEnd = state.marker && !next.marker && !opening.marker;
            result.push_back({implicitEnd ? at : end + 1, next});
        }
        state = next;
        at = end + 1;
    }
    return result;
}
std::vector<SyntaxSpan> syntaxSpans(std::wstring_view s, FenceState state, bool partialFirstLine) {
    std::vector<SyntaxSpan> spans;
    for (size_t at = 0; at < s.size();) {
        size_t e = s.find(L'\n', at);
        if (e == s.npos)
            e = s.size();
        auto line = s.substr(at, e - at), t = trim(line);
        auto next = partialFirstLine && !at ? state : scanFenceLine(line, state);
        bool code = state.marker != 0 && next.marker != 0;
        if (next != state) {
            spans.push_back({at, e - at, 1});
        } else if (!code && (t.starts_with(L"#") || t.starts_with(L">") || t.starts_with(L"- ") ||
                             t.starts_with(L"* ")))
            spans.push_back({at, e - at, 1});
        for (size_t p = at; p < e; ++p) {
            if (s[p] == '"' || s[p] == '\'' || (!code && s[p] == '`')) {
                auto q = s.find(s[p], p + 1);
                if (q < e) {
                    spans.push_back({p, q - p + 1, 2});
                    p = q;
                }
            } else if (code && p + 1 < e && s[p] == '/' && s[p + 1] == '/') {
                spans.push_back({p, e - p, 3});
                break;
            } else if (code && iswdigit(s[p]) && (p == at || !iswalnum(s[p - 1]))) {
                auto q = p + 1;
                while (q < e && (iswdigit(s[q]) || s[q] == '.'))
                    ++q;
                spans.push_back({p, q - p, 2});
                p = q - 1;
            } else if (code && iswalpha(s[p])) {
                auto q = p + 1;
                while (q < e && (iswalnum(s[q]) || s[q] == '_'))
                    ++q;
                auto token = s.substr(p, q - p);
                constexpr std::wstring_view keys[] = {L"if",     L"else",   L"for",     L"while", L"return",
                                                      L"class",  L"const",  L"let",     L"var",   L"function",
                                                      L"def",    L"public", L"private", L"void",  L"int",
                                                      L"string", L"true",   L"false",   L"null",  L"import",
                                                      L"from",   L"using",  L"new",     L"async", L"await"};
                if (std::find(std::begin(keys), std::end(keys), token) != std::end(keys))
                    spans.push_back({p, q - p, 1});
                p = q - 1;
            } else if (!code && (s[p] == '[' || s[p] == '*' || s[p] == '_' || s[p] == '~'))
                spans.push_back({p, 1, 1});
        }
        state = next;
        at = e + 1;
    }
    return spans;
}
std::wstring replaceMatches(std::wstring_view source, std::wstring_view needle, std::wstring_view replacement,
                            bool matchCase, bool wholeWord, const std::atomic_bool &cancel) {
    if (needle.empty())
        return std::wstring(source);
    std::wstring haystack(source), query(needle);
    if (!matchCase) {
        CharUpperBuffW(haystack.data(), (DWORD)haystack.size());
        CharUpperBuffW(query.data(), (DWORD)query.size());
    }
    std::wstring out;
    out.reserve(source.size());
    size_t at = 0;
    auto word = [](wchar_t c) {
        WORD type = 0, marks = 0;
        GetStringTypeW(CT_CTYPE1, &c, 1, &type);
        GetStringTypeW(CT_CTYPE3, &c, 1, &marks);
        return (type & (C1_ALPHA | C1_DIGIT)) || (marks & (C3_NONSPACING | C3_VOWELMARK)) || c == '_';
    };
    while (at < source.size()) {
        if (cancel.load())
            return {};
        auto found = haystack.find(query, at);
        if (found == haystack.npos) {
            out += source.substr(at);
            break;
        }
        bool match =
            !wholeWord || ((!found || !word(source[found - 1])) &&
                           (found + query.size() == source.size() || !word(source[found + query.size()])));
        out += source.substr(at, found - at);
        out += match ? replacement : source.substr(found, 1);
        at = found + (match ? query.size() : 1);
        if (out.size() > 500000000)
            throw std::runtime_error("The replacement would make this document too large.");
    }
    return out;
}
std::wstring rebaseLocalLinks(std::wstring_view source, const std::filesystem::path &from,
                              const std::filesystem::path &to) {
    if (from.empty() || std::filesystem::absolute(from) == std::filesystem::absolute(to))
        return std::wstring(source);
    struct State {
        std::string bytes;
        std::filesystem::path from, to;
        std::filesystem::path sourceFile;
        std::map<size_t, std::pair<size_t, std::string>> replacements;
        std::exception_ptr error;
        std::vector<std::vector<std::pair<size_t, size_t>>> htmlRegions;
        bool htmlContinuation = false;
        unsigned imageDepth = 0;
        std::optional<std::wstring> destination(std::wstring raw) {
            if (raw.empty() || raw[0] == '#' || hasUrlScheme(raw) || raw.starts_with(L"//"))
                return {};
            auto suffix = raw.find_first_of(L"#?");
            auto path = raw.substr(0, suffix), fragment = suffix == raw.npos ? L"" : raw.substr(suffix);
            if (!path.empty() && from == to)
                return {};
            std::wstring decoded(path.size() + 1, L'\0');
            DWORD n = (DWORD)decoded.size();
            if (FAILED(UrlUnescapeW(path.data(), decoded.data(), &n, URL_UNESCAPE_AS_UTF8)))
                return {};
            decoded.resize(n);
            std::filesystem::path target(decoded);
            if (target.is_absolute())
                return {};
            target = target.empty() ? sourceFile : (from / target).lexically_normal();
            auto relative = target.lexically_relative(to);
            auto destination = markdownFileDestination(relative.empty() ? target : relative);
            std::wstring encoded;
            for (auto c : destination) {
                if (c == ' ')
                    encoded += L"%20";
                else if (c == '(')
                    encoded += L"%28";
                else if (c == ')')
                    encoded += L"%29";
                else if (c == '<')
                    encoded += L"%3C";
                else if (c == '>')
                    encoded += L"%3E";
                else
                    encoded += c;
            }
            for (auto c : fragment) {
                if (c == '&')
                    encoded += L"&amp;";
                else if (c == '(')
                    encoded += L"%28";
                else if (c == ')')
                    encoded += L"%29";
                else if (c == '<')
                    encoded += L"%3C";
                else if (c == '>')
                    encoded += L"%3E";
                else if (c == ' ')
                    encoded += L"%20";
                else if (c == '\\')
                    encoded += L"%5C";
                else
                    encoded += c;
            }
            return encoded;
        }

    } state{toUtf8(source), std::filesystem::absolute(from).parent_path(),
            std::filesystem::absolute(to).parent_path(), std::filesystem::absolute(from)};
    MD_PARSER parser{};
    parser.flags = MD_DIALECT_GITHUB;
    parser.enter_block = parser.leave_block = [](MD_BLOCKTYPE, void *, void *) -> int { return 0; };
    parser.leave_span = [](MD_SPANTYPE type, void *, void *data) -> int {
        auto &s = *(State *)data;
        if (type == MD_SPAN_IMG && s.imageDepth)
            --s.imageDepth;
        return 0;
    };
    parser.text = [](MD_TEXTTYPE type, const char *text, MD_SIZE size, void *data) -> int {
        auto &s = *(State *)data;
        if (type != MD_TEXT_HTML || s.imageDepth) {
            s.htmlContinuation = false;
            return 0;
        }
        try {
            auto pointer = (uintptr_t)text, begin = (uintptr_t)s.bytes.data();
            if (pointer < begin || pointer > begin + s.bytes.size() ||
                size > begin + s.bytes.size() - pointer)
                return 0;
            auto offset = (size_t)(pointer - begin);
            if (!s.htmlContinuation)
                s.htmlRegions.emplace_back();
            s.htmlRegions.back().emplace_back(offset, size);
            s.htmlContinuation = true;
        } catch (...) {
            s.error = std::current_exception();
            return 1;
        }
        return 0;
    };
    parser.enter_span = [](MD_SPANTYPE type, void *detail, void *data) -> int {
        auto &s = *(State *)data;
        try {
            if (s.imageDepth) {
                if (type == MD_SPAN_IMG)
                    ++s.imageDepth;
                return 0;
            }
            if (type == MD_SPAN_IMG)
                ++s.imageDepth;
            if (type != MD_SPAN_A && type != MD_SPAN_IMG)
                return 0;
            auto attr =
                type == MD_SPAN_A ? ((MD_SPAN_A_DETAIL *)detail)->href : ((MD_SPAN_IMG_DETAIL *)detail)->src;
            auto begin = (uintptr_t)s.bytes.data(), pointer = (uintptr_t)attr.raw_text;
            if (pointer < begin || pointer > begin + s.bytes.size() ||
                attr.raw_size > begin + s.bytes.size() - pointer)
                return 0;
            std::wstring raw;
            for (size_t i = 0; attr.substr_offsets[i] < attr.size; ++i) {
                auto part = fromUtf8(std::string_view(attr.text + attr.substr_offsets[i],
                                                      attr.substr_offsets[i + 1] - attr.substr_offsets[i]));
                raw += attr.substr_types[i] == MD_TEXT_ENTITY ? entity(part) : part;
            }
            if (auto encoded = s.destination(std::move(raw)))
                s.replacements[(size_t)(pointer - begin)] = {attr.raw_size, toUtf8(*encoded)};
        } catch (...) {
            s.error = std::current_exception();
            return 1;
        }
        return 0;
    };
    md_parse(state.bytes.data(), (MD_SIZE)state.bytes.size(), &parser, &state);
    if (state.error)
        std::rethrow_exception(state.error);
    std::string rawTag;
    for (const auto &region : state.htmlRegions) {
        struct Segment {
            size_t logical, source, length;
        };
        std::vector<Segment> segments;
        std::string assembled;
        size_t previousEnd = region.front().first;
        for (auto [offset, length] : region) {
            if (previousEnd < offset &&
                std::string_view(state.bytes).substr(previousEnd, offset - previousEnd).find('\n') !=
                    std::string_view::npos &&
                !assembled.empty() && assembled.back() != '\n')
                assembled += '\n';
            segments.push_back({assembled.size(), offset, length});
            assembled.append(state.bytes, offset, length);
            previousEnd = offset + length;
        }
        std::string_view html(assembled);
        auto sourcePosition = [&](size_t logical) {
            auto segment = std::upper_bound(segments.begin(), segments.end(), logical,
                                            [](size_t at, const Segment &s) { return at < s.logical; });
            if (segment == segments.begin())
                return std::string::npos;
            --segment;
            return logical - segment->logical <= segment->length
                       ? segment->source + logical - segment->logical
                       : std::string::npos;
        };
        std::string lower(html);
        for (auto &c : lower)
            if (c >= 'A' && c <= 'Z')
                c += 'a' - 'A';
        auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; };
        for (size_t at = 0; at < html.size();) {
            if (!rawTag.empty()) {
                auto close = lower.find("</" + rawTag, at);
                if (close == lower.npos)
                    break;
                auto after = close + rawTag.size() + 2;
                if (after < lower.size() && lower[after] != '>' && lower[after] != '/' &&
                    !space(lower[after])) {
                    at = after;
                    continue;
                }
                at = close;
                rawTag.clear();
            }
            at = html.find('<', at);
            if (at == html.npos)
                break;
            if (html.substr(at, 4) == "<!--") {
                auto end = html.find("-->", at + 4);
                if (end == html.npos)
                    break;
                at = end + 3;
                continue;
            }
            if (html.substr(at, 9) == "<![CDATA[") {
                auto end = html.find("]]>", at + 9);
                if (end == html.npos)
                    break;
                at = end + 3;
                continue;
            }
            if (at + 1 < html.size() && (html[at + 1] == '!' || html[at + 1] == '?')) {
                char quote = 0;
                for (++at; at < html.size(); ++at) {
                    auto c = html[at];
                    if (quote) {
                        if (c == quote)
                            quote = 0;
                    } else if (c == '"' || c == '\'')
                        quote = c;
                    else if (c == '>') {
                        ++at;
                        break;
                    }
                }
                continue;
            }
            size_t name = at + 1, nameEnd = name;
            while (nameEnd < lower.size() &&
                   ((lower[nameEnd] >= 'a' && lower[nameEnd] <= 'z') ||
                    (lower[nameEnd] >= '0' && lower[nameEnd] <= '9') || lower[nameEnd] == '-'))
                ++nameEnd;
            if (nameEnd == name) {
                ++at;
                continue;
            }
            auto tag = std::string_view(lower).substr(name, nameEnd - name);
            size_t end = nameEnd;
            char quote = 0;
            for (; end < html.size(); ++end) {
                auto c = html[end];
                if (quote) {
                    if (c == quote)
                        quote = 0;
                } else if (c == '"' || c == '\'')
                    quote = c;
                else if (c == '>')
                    break;
            }
            if (end == html.size())
                break;
            if (tag == "script" || tag == "style" || tag == "textarea" || tag == "title")
                rawTag = tag;
            bool selected = false;
            for (size_t p = nameEnd; p < end;) {
                while (p < end && (space(html[p]) || html[p] == '/'))
                    ++p;
                auto attributeStart = p;
                while (p < end && !space(html[p]) && html[p] != '=' && html[p] != '/')
                    ++p;
                auto attribute = std::string_view(lower).substr(attributeStart, p - attributeStart);
                while (p < end && space(html[p]))
                    ++p;
                if (p == end || html[p] != '=')
                    continue;
                ++p;
                while (p < end && space(html[p]))
                    ++p;
                char delimiter = p < end && (html[p] == '"' || html[p] == '\'') ? html[p++] : 0;
                auto valueStart = p;
                while (p < end && (delimiter ? html[p] != delimiter : !space(html[p])))
                    ++p;
                auto valueEnd = p;
                if (delimiter && p < end)
                    ++p;
                bool wanted = (tag == "a" && attribute == "href") || (tag == "img" && attribute == "src") ||
                              (tag == "source" && attribute == "srcset");
                if (!wanted || selected)
                    continue;
                selected = true;
                auto value = entity(fromUtf8(html.substr(valueStart, valueEnd - valueStart)));
                std::wstring descriptor;
                if (attribute == "srcset") {
                    auto trimmed = trim(value);
                    auto split = trimmed.find_first_of(L" \t\r\n\f");
                    if (trimmed.find(',') != trimmed.npos ||
                        (split != trimmed.npos && trim(trimmed.substr(split)) != L"1x"))
                        continue;
                    if (split != trimmed.npos)
                        descriptor = L" 1x";
                    value = trimmed.substr(0, split);
                }
                if (auto destination = state.destination(std::move(value))) {
                    auto sourceStart = sourcePosition(valueStart), sourceEnd = sourcePosition(valueEnd);
                    if (sourceStart == std::string::npos || sourceEnd == std::string::npos ||
                        sourceEnd - sourceStart != valueEnd - valueStart)
                        continue;
                    std::wstring escaped;
                    for (auto c : *destination)
                        escaped += c == '\'' ? L"%27" : c == '"' ? L"%22" : std::wstring(1, c);
                    escaped += descriptor;
                    state.replacements[sourceStart] = {sourceEnd - sourceStart, toUtf8(escaped)};
                }
            }
            at = end + 1;
        }
    }
    std::string result;
    size_t at = 0;
    for (auto &[offset, replacement] : state.replacements) {
        if (offset < at)
            continue;
        result.append(state.bytes, at, offset - at);
        result += replacement.second;
        at = offset + replacement.first;
    }
    result.append(state.bytes, at);
    return fromUtf8(result);
}
} // namespace vm
