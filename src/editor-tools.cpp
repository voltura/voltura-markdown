#include "editor-tools.h"
#include "md4c.h"
#include "search.h"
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
// Index of the first space or tab following a list marker.
size_t markerEnd(std::wstring_view line, size_t at) {
    auto start = at;
    if (at < line.size() && (line[at] == L'-' || line[at] == L'+' || line[at] == L'*'))
        ++at;
    else {
        while (at < line.size() && line[at] >= L'0' && line[at] <= L'9')
            ++at;
        if (at == start || at - start > 9 || at == line.size() || (line[at] != L'.' && line[at] != L')'))
            return start;
        ++at;
    }
    return at < line.size() && (line[at] == L' ' || line[at] == L'\t') ? at : start;
}
} // namespace
std::optional<TextEdit> continueMarkdown(std::wstring_view line, size_t caret) {
    caret = std::min(caret, line.size());
    auto prefix = line.substr(0, caret);
    size_t p = 0;
    while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
        ++p;
    size_t indent = p, lastQuote = p;
    while (p < prefix.size() && prefix[p] == '>') {
        lastQuote = p;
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
    std::wstring continuation(prefix.substr(0, quote));
    size_t markerStart = p;
    for (;;) {
        auto after = markerEnd(prefix, p);
        if (after == p)
            break;
        markerStart = p;
        p = after;
        while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
            ++p;
        if (markerEnd(prefix, p) != p) {
            // Continue an inner list under the parent's content column.
            for (size_t j = markerStart; j < p; ++j)
                continuation += prefix[j] == L'\t' ? L'\t' : L' ';
            continue;
        }
        if (after - markerStart == 1)
            marker = prefix.substr(markerStart, p - markerStart);
        else {
            auto number = std::stoul(std::wstring(prefix.substr(markerStart, after - 1 - markerStart)));
            marker = std::to_wstring(std::min(number + 1, 999999999ul));
            marker += prefix.substr(after - 1, p - after + 1);
        }
        break;
    }
    if (!marker.empty() && p + 3 <= prefix.size() && prefix[p] == '[' &&
        (prefix[p + 1] == ' ' || prefix[p + 1] == 'x' || prefix[p + 1] == 'X') && prefix[p + 2] == ']' &&
        (p + 3 == line.size() || line[p + 3] == ' ' || line[p + 3] == '\t')) {
        marker += L"[ ]";
        p += 3;
        while (p < prefix.size() && (prefix[p] == ' ' || prefix[p] == '\t'))
            marker += prefix[p++];
    }
    if (marker.empty() && quote == indent && !indent)
        return {};
    if (p > indent && trim(prefix.substr(p)).empty() && caret == line.size()) {
        auto remove = marker.empty() ? lastQuote : markerStart;
        return TextEdit{remove, caret - remove, L"", 0, 0};
    }
    std::wstring next = L"\n" + continuation + marker;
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
    std::vector<unsigned> beforeQuote;
    if (state.marker) {
        // Closing delimiters may shed only the containers of their opening delimiter.
        for (unsigned q = 0; q < state.quotes; ++q) {
            auto n = line.find_first_not_of(L" ");
            if (n == line.npos)
                return {};
            auto minimum = q < state.beforeQuote.size() ? state.beforeQuote[q] : 0u;
            if (n < minimum || n - minimum > 3 || line[n] != '>')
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
                return {};
            if (line[n] != '>') {
                auto tail = line.substr(n);
                auto end = markerEnd(tail, 0);
                if (!end)
                    break;
                auto content = tail.find_first_not_of(L" ", end);
                if (content == tail.npos || content - end > 4)
                    return {};
                indent += (unsigned)(n + content);
                line = tail.substr(content);
                continue;
            }
            if (indent) {
                beforeQuote.resize(quotes + 1);
                beforeQuote[quotes] = indent;
                indent = 0;
            }
            ++quotes;
            line.remove_prefix(n + 1);
            if (!line.empty() && line.front() == ' ')
                line.remove_prefix(1);
        }
    }
    auto leading = line.find_first_not_of(L" ");
    if (leading == line.npos || leading > 3)
        return state;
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
        return {line.front(), n, quotes, indent, std::move(beforeQuote)};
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
        bool clipped = partialFirstLine && !at;
        auto next = clipped ? state : scanFenceLine(line, state);
        bool code = state.marker != 0 && next.marker != 0;
        if (next != state) {
            spans.push_back({at, e - at, 1});
        } else if (!code && !clipped && !t.empty()) {
            size_t hashes = 0;
            while (hashes < t.size() && t[hashes] == L'#')
                ++hashes;
            bool heading = hashes && hashes <= 6 &&
                           (hashes == t.size() || t[hashes] == L' ' || t[hashes] == L'\t') &&
                           line.find_first_not_of(L' ') <= 3 && line.front() != L'\t';
            if (heading || t.starts_with(L">") || markerEnd(t, 0))
                spans.push_back({at, e - at, 1});
        }
        for (size_t p = at; p < e; ++p) {
            if (!code && s[p] == L'\\' && p + 1 < e && s[p + 1] < 128 && iswpunct(s[p + 1])) {
                ++p;
            } else if (!code && s[p] == L'`') {
                auto length = [&](size_t i) {
                    size_t end = i + 1;
                    while (end < e && s[end] == L'`')
                        ++end;
                    return end - i;
                };
                auto n = length(p);
                size_t start = p;
                p += n - 1;
                for (auto q = p + 1; q < e;) {
                    if (s[q] != L'`') {
                        ++q;
                        continue;
                    }
                    auto run = length(q);
                    q += run;
                    if (n == run) {
                        spans.push_back({start, q - start, 2});
                        p = q - 1;
                        break;
                    }
                }
            } else if (s[p] == '"' || s[p] == '\'') {
                auto q = p + 1;
                while (q < e && s[q] != s[p]) {
                    if (s[q] == L'\\' && q + 1 < e)
                        ++q;
                    ++q;
                }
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
    std::wstring out;
    out.reserve(source.size());
    size_t at = 0;
    auto append = [&](std::wstring_view part) {
        if (out.size() + part.size() > 500000000)
            throw std::runtime_error("The replacement would make this document too large.");
        out += part;
    };
    for (size_t i = 0; i < source.size();) {
        if (cancel.load())
            return {};
        if (matchesAt(source, needle, i, {matchCase, wholeWord})) {
            append(source.substr(at, i - at));
            append(replacement);
            at = i += needle.size();
        } else
            ++i;
    }
    append(source.substr(at));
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
            if (tag == "script" || tag == "style" || tag == "textarea" || tag == "title" || tag == "xmp" ||
                tag == "iframe" || tag == "noembed" || tag == "noframes" || tag == "plaintext")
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
                auto decodedValue = entity(fromUtf8(html.substr(valueStart, valueEnd - valueStart)));
                auto value = std::wstring(trim(decodedValue));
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
                        escaped += c == '\''                           ? L"%27"
                                   : c == '"'                          ? L"%22"
                                   : c == ',' && attribute == "srcset" ? L"%2C"
                                                                       : std::wstring(1, c);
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
