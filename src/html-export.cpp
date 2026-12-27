#include "editor-tools.h"
#include <algorithm>
#include <cwctype>
#include <functional>
#include <shlwapi.h>

namespace vm {
namespace {
std::wstring escape(std::wstring_view s) {
    std::wstring out;
    for (auto c : s) {
        if (c == '&')
            out += L"&amp;";
        else if (c == '<')
            out += L"&lt;";
        else if (c == '>')
            out += L"&gt;";
        else if (c == '"')
            out += L"&quot;";
        else
            out += c;
    }
    return out;
}
std::wstring safeUrl(std::wstring_view value) {
    std::wstring test(value);
    std::transform(test.begin(), test.end(), test.begin(), towlower);
    if (test.find_first_of(L"\r\n\t") != test.npos)
        return {};
    if (hasUrlScheme(test) && !test.starts_with(L"https:") && !test.starts_with(L"http:") &&
        !test.starts_with(L"mailto:") && !test.starts_with(L"file:"))
        return {};
    return escape(value);
}
std::wstring exportUrl(std::wstring_view value, const std::filesystem::path &document) {
    bool drive =
        value.size() > 2 && iswalpha(value[0]) && value[1] == ':' && (value[2] == '/' || value[2] == '\\');
    if (value.empty() || value[0] == '#' || (!drive && hasUrlScheme(value)) || value.starts_with(L"//"))
        return safeUrl(value);
    auto split = value.find_first_of(L"#?");
    auto pathPart = std::wstring(value.substr(0, split));
    auto suffix = split == value.npos ? L"" : std::wstring(value.substr(split));
    std::wstring decoded(pathPart.size() + 1, L'\0');
    DWORD size = (DWORD)decoded.size();
    if (FAILED(UrlUnescapeW(pathPart.data(), decoded.data(), &size, URL_UNESCAPE_AS_UTF8)))
        return {};
    decoded.resize(size);
    std::filesystem::path path(decoded);
    if (path.empty() && !document.empty())
        path = std::filesystem::absolute(document);
    if (path.is_relative()) {
        if (document.empty())
            return safeUrl(value);
        path = std::filesystem::absolute(document).parent_path() / path;
    }
    // UrlCreateFromPathW can escape accented characters using the ANSI code
    // page. URL consumers (including our reader) decode percent bytes as UTF-8.
    auto encoded = toUtf8(path.lexically_normal().generic_wstring());
    std::wstring url = encoded.starts_with("//") ? L"file:" : L"file:///";
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (unsigned char c : encoded) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            std::string_view("/:-._~").find((char)c) != std::string_view::npos)
            url += (wchar_t)c;
        else {
            url += L'%';
            url += hex[c >> 4];
            url += hex[c & 15];
        }
    }
    return safeUrl(url + suffix);
}
// One stack per HTML flow, including nested table cells. Presentation markers
// stay in the plain-text clipboard, while HTML lists use real list structure.
struct Containers {
    std::wstring &html;
    struct List {
        bool ordered;
        int64_t next;
    };
    std::vector<List> lists;
    Alert alert = Alert::None;
    size_t alertDepth = 0;
    explicit Containers(std::wstring &out) : html(out) {}
    void closeLists(size_t count) {
        while (lists.size() > count) {
            html += lists.back().ordered ? L"</li></ol>" : L"</li></ul>";
            lists.pop_back();
        }
    }
    void closeAlert() {
        if (alert != Alert::None) {
            closeLists(alertDepth);
            html += L"</aside>";
            alert = Alert::None;
        }
    }
    void finish() {
        closeAlert();
        closeLists(0);
    }
    size_t next(const Block &b, std::wstring_view text) {
        if (alert != b.alert || b.alertTitle || b.indent < alertDepth)
            closeAlert();
        closeLists(b.indent);
        if (b.listItem && b.indent) {
            if (lists.size() == b.indent && (b.firstItem || lists.back().ordered != b.ordered))
                closeLists(b.indent - 1);
            if (lists.size() < b.indent) {
                if (b.ordered) {
                    html += L"<ol";
                    if (b.ordinal != 1)
                        html += L" start=\"" + std::to_wstring(b.ordinal) + L"\"";
                    html += L">";
                } else
                    html += L"<ul>";
                lists.push_back({b.ordered, b.ordinal});
            } else
                html += L"</li>";
            html += L"<li";
            if (b.ordered && lists.back().next != b.ordinal)
                html += L" value=\"" + std::to_wstring(b.ordinal) + L"\"";
            if (b.task)
                html += L" class=\"task-list-item\"";
            html += L">";
            lists.back().next = (int64_t)b.ordinal + 1;
            if (b.task && b.start < text.size())
                html += text[b.start] == L'☑' ? L"<input type=\"checkbox\" disabled checked> "
                                              : L"<input type=\"checkbox\" disabled> ";
        }
        if (alert != b.alert && b.alert != Alert::None) {
            static const wchar_t *names[] = {L"", L"note", L"tip", L"important", L"warning", L"caution"};
            alert = b.alert;
            alertDepth = lists.size();
            html += L"<aside class=\"markdown-alert markdown-alert-";
            html += names[(unsigned)alert];
            html += L"\">";
        }
        if (!b.listItem)
            return 0;
        auto prefix = text.substr(b.start, std::min(b.length, 20u)).find(L"  ");
        return prefix == text.npos ? 0 : prefix + 2;
    }
};
} // namespace
std::string exportHtml(const Document &d) {
    std::wstring html =
        L"<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" "
        L"content=\"width=device-width\"><meta http-equiv=\"Content-Security-Policy\" content=\"default-src "
        L"'none'; img-src https: http: file:; style-src 'unsafe-inline'; base-uri 'none'\"><title>" +
        escape(d.path.empty() ? L"Untitled" : d.path.filename().wstring()) +
        L"</title><style>body{font:17px/1.6 system-ui,sans-serif;max-width:900px;margin:40px auto;padding:0 "
        L"24px;color:#202938}p,td,th,blockquote{white-space:pre-wrap}pre,code{font-family:Consolas,monospace;"
        L"background:#f0f2f5}pre{padding:16px;"
        L"white-space:pre-wrap}table{border-collapse:collapse;width:100%}td,th{border:1px solid "
        L"#ccd2dc;padding:6px 12px}img{max-width:100%}blockquote{border-left:3px solid "
        L"#ccd2dc;margin-left:0;padding-left:20px}li>p:first-child,.task-list-item>input+p{display:inline}"
        L".task-list-item{list-style:none}.markdown-alert{--ink:#155ecc;border-left:4px solid var(--ink);"
        L"padding-left:16px;margin:1em 0}.markdown-alert>:first-child{color:var(--ink)}"
        L".markdown-alert-tip{--ink:#14703b}.markdown-alert-important{--ink:#7542bf}"
        L".markdown-alert-warning{--ink:#915300}.markdown-alert-caution{--ink:#bb292a}@media "
        L"print{body{max-width:none;margin:0}pre,table,img{break-inside:avoid}a{color:inherit}}</style></"
        L"head><body>";
    auto emitImage = [&](std::wstring &output, const Block &imageBlock) {
        auto &image = *imageBlock.image;
        auto url = exportUrl(image.url, d.path);
        auto linked = std::find_if(imageBlock.runs.begin(), imageBlock.runs.end(),
                                   [](const Run &run) { return !run.link.empty(); });
        auto href = linked == imageBlock.runs.end() ? std::wstring{} : exportUrl(linked->link, d.path);
        if (!href.empty())
            output += L"<a href=\"" + href + L"\">";
        bool picture = !image.lightUrl.empty() || !image.darkUrl.empty();
        if (picture) {
            output += L"<picture>";
            if (!image.darkUrl.empty())
                output += L"<source media=\"(prefers-color-scheme: dark)\" srcset=\"" +
                          exportUrl(image.darkUrl, d.path) + L"\">";
            if (!image.lightUrl.empty())
                output += L"<source media=\"(prefers-color-scheme: light)\" srcset=\"" +
                          exportUrl(image.lightUrl, d.path) + L"\">";
        }
        auto alt = std::wstring_view(d.text).substr(imageBlock.start, imageBlock.length);
        output += L"<img src=\"" + url + L"\" alt=\"" + escape(alt == L"\ufffc" ? L"" : alt) + L"\"";
        if (image.width)
            output += L" width=\"" + std::to_wstring(image.width) + L"\"";
        if (image.height)
            output += L" height=\"" + std::to_wstring(image.height) + L"\"";
        output += picture ? L"></picture>" : L">";
        if (!href.empty())
            output += L"</a>";
    };
    auto inlineText = [&](const Block &b, size_t start, size_t length) {
        std::wstring out;
        auto plain = [&](size_t at, size_t count) {
            auto value = escape(std::wstring_view(d.text).substr(at, count));
            if (b.kind != Kind::Code)
                for (size_t p = 0; (p = value.find(L'\n', p)) != value.npos; p += 4)
                    value.replace(p, 1, L"<br>");
            return value;
        };
        size_t index = 0;
        auto text = [&](size_t at, size_t count) {
            if (!b.image || !b.image->icons)
                return plain(at, count);
            std::wstring result;
            auto &icons = *b.image->icons;
            const size_t end = at + count;
            while (index < icons.size() && icons[index].start < end) {
                auto &icon = icons[index++];
                if (icon.start < at)
                    continue;
                result += plain(at, icon.start - at);
                emitImage(result, icon);
                at = icon.start + icon.length;
            }
            if (at < end)
                result += plain(at, end - at);
            return result;
        };
        size_t end = std::min(start + length, d.text.size()), at = start;
        uint32_t activeLink = 0;
        for (auto &run : b.runs) {
            size_t a = std::max<size_t>(start, run.start),
                   e = std::min<size_t>(end, (size_t)run.start + run.length);
            if (e <= a)
                continue;
            if (activeLink && (activeLink != run.linkId || a != at)) {
                out += L"</a>";
                activeLink = 0;
            }
            if (a > at)
                out += text(at, a - at);
            if (!activeLink && !run.link.empty()) {
                auto link = exportUrl(run.link, d.path);
                if (!link.empty()) {
                    out += L"<a href=\"" + link + L"\">";
                    activeLink = run.linkId;
                }
            }
            if (run.style & Bold)
                out += L"<strong>";
            if (run.style & Italic)
                out += L"<em>";
            if (run.style & Underline)
                out += L"<u>";
            if (run.style & Strike)
                out += L"<del>";
            if ((run.style & Mono) && b.kind != Kind::Code)
                out += L"<code>";
            if (run.style & Keycap)
                out += L"<kbd>";
            if (run.style & Subscript)
                out += L"<sub>";
            if (run.style & Superscript)
                out += L"<sup>";
            if (run.style & Small)
                out += L"<small>";
            out += text(a, e - a);
            if (run.style & Small)
                out += L"</small>";
            if (run.style & Superscript)
                out += L"</sup>";
            if (run.style & Subscript)
                out += L"</sub>";
            if (run.style & Keycap)
                out += L"</kbd>";
            if ((run.style & Mono) && b.kind != Kind::Code)
                out += L"</code>";
            if (run.style & Strike)
                out += L"</del>";
            if (run.style & Underline)
                out += L"</u>";
            if (run.style & Italic)
                out += L"</em>";
            if (run.style & Bold)
                out += L"</strong>";
            at = e;
        }
        if (activeLink)
            out += L"</a>";
        if (at < end)
            out += text(at, end - at);
        return out;
    };
    std::function<void(const Blocks &, unsigned)> render = [&](const Blocks &blocks,
                                                               unsigned enclosingQuotes) {
        Containers containers(html);
        bool table = false, gridOpen = false;
        int32_t tableIdentity = 0;
        unsigned tableQuotes = 0;
        bool codeOpen = false;
        uint32_t codeIdentity = 0;
        unsigned codeQuotes = 0;
        std::wstring textTag;
        uint32_t textIdentity = 0;
        unsigned textQuotes = 0;
        auto closeText = [&] {
            if (textTag.empty())
                return;
            html += L"</" + textTag + L">";
            for (unsigned q = 0; q < textQuotes; ++q)
                html += L"</blockquote>";
            textTag.clear();
        };
        auto closeCode = [&] {
            if (!codeOpen)
                return;
            html += L"</code></pre>";
            for (unsigned q = 0; q < codeQuotes; ++q)
                html += L"</blockquote>";
            codeOpen = false;
        };
        uint32_t groupIdentity = UINT32_MAX;
        std::wstring openSection;
        const void *tracks = nullptr;
        auto openTable = [&](unsigned quotes) {
            tableQuotes = quotes;
            for (unsigned q = 0; q < quotes; ++q)
                html += L"<blockquote>";
            html += L"<table>";
        };
        auto closeTable = [&] {
            if (!table && !gridOpen)
                return;
            if (!openSection.empty())
                html += L"</" + openSection + L">";
            html += L"</table>";
            for (unsigned q = 0; q < tableQuotes; ++q)
                html += L"</blockquote>";
            table = gridOpen = false;
            openSection.clear();
            groupIdentity = UINT32_MAX;
        };
        auto beginSection = [&](TableSection type, uint32_t identity) {
            if (groupIdentity == identity)
                return;
            if (!openSection.empty())
                html += L"</" + openSection + L">";
            openSection = type == TableSection::Head   ? L"thead"
                          : type == TableSection::Foot ? L"tfoot"
                                                       : L"tbody";
            groupIdentity = identity;
            html += L"<" + openSection + L">";
        };
        for (size_t blockIndex = 0; blockIndex < blocks.size(); ++blockIndex) {
            const auto &b = blocks[blockIndex];
            bool imageBlock = (b.kind == Kind::Image && b.image) || (b.image && b.image->inlineImages);
            bool headingPart = !textTag.empty() && textTag.front() == L'h' && b.level &&
                               (imageBlock || b.kind == Kind::Paragraph);
            bool textBlock = (b.kind == Kind::Paragraph || b.kind == Kind::Heading) && !imageBlock;
            if (!textTag.empty() && !headingPart &&
                (!textBlock || !b.continuation || b.codeStart != textIdentity))
                closeText();
            if (codeOpen && (b.kind != Kind::Code || b.codeStart != codeIdentity))
                closeCode();
            if (gridOpen && (!b.table || !b.table->continued || tracks != b.table->tracks.get()))
                closeTable();
            if (table && (b.kind != Kind::Table || b.table || b.ordinal != tableIdentity ||
                          (b.markdownTable && b.header && !b.continuation)))
                closeTable();
            auto markerSize = containers.next(b, d.text);
            unsigned depth = b.quote - (b.alert != Alert::None && b.quote > 0);
            unsigned quotes = depth > enclosingQuotes ? depth - enclosingQuotes : 0;
            if (b.table) {
                if (!gridOpen) {
                    openTable(quotes);
                    gridOpen = true;
                    tracks = b.table->tracks.get();
                }
                if (b.table->captions) {
                    html += L"<caption>";
                    render(*b.table->captions, depth);
                    html += L"</caption>";
                }
                if (!b.table->continued && b.table->declaredColumns) {
                    html += L"<colgroup>";
                    for (auto &column : *b.table->declaredColumns) {
                        html += L"<col";
                        if (column.pixels || column.percent)
                            html +=
                                L" width=\"" +
                                std::to_wstring((unsigned)(column.percent ? column.percent : column.pixels)) +
                                (column.percent ? L"%" : L"") + L"\"";
                        html += L">";
                    }
                    html += L"</colgroup>";
                }
                std::vector<const Cell *> ordered;
                for (auto &cell : b.cells)
                    ordered.push_back(&cell);
                std::stable_sort(ordered.begin(), ordered.end(), [](const Cell *a, const Cell *b) {
                    return a->row != b->row ? a->row < b->row : a->column < b->column;
                });
                size_t at = 0;
                for (auto &group : b.table->groups) {
                    beginSection(group.section, group.identity);
                    for (unsigned row = group.first; row < group.first + group.rows; ++row) {
                        html += L"<tr>";
                        while (at < ordered.size() && ordered[at]->row == row) {
                            auto &cell = *ordered[at++];
                            auto tag = cell.header ? L"th" : L"td";
                            html += L"<" + std::wstring(tag) + L" colspan=\"" +
                                    std::to_wstring(cell.colSpan) + L"\" rowspan=\"" +
                                    std::to_wstring(cell.rowSpan) + L"\" style=\"text-align:" +
                                    (cell.align == 3   ? L"right"
                                     : cell.align == 2 ? L"center"
                                                       : L"left") +
                                    L";vertical-align:" +
                                    (cell.verticalAlign == 1   ? L"top"
                                     : cell.verticalAlign == 3 ? L"bottom"
                                                               : L"middle") +
                                    L"\"";
                            if (cell.width)
                                html += L" width=\"" + std::to_wstring(cell.width) +
                                        (cell.percent ? L"%" : L"") + L"\"";
                            html += L">";
                            if (cell.content)
                                render(*cell.content, depth);
                            else
                                html += inlineText(b, cell.start, cell.length);
                            html += L"</" + std::wstring(tag) + L">";
                        }
                        html += L"</tr>";
                    }
                }
                if (!b.table->continues)
                    closeTable();
            } else if (b.kind == Kind::Table) {
                if (!table) {
                    openTable(quotes);
                    tableIdentity = b.ordinal;
                    table = true;
                }
                if (!b.markdownTable)
                    beginSection((TableSection)b.level, b.codeStart);
                // The reader bounds the layout of a long row in pieces. Rejoin
                // columns independently to restore the single logical row.
                auto first = blockIndex;
                while (blockIndex + 1 < blocks.size() && blocks[blockIndex + 1].kind == Kind::Table &&
                       blocks[blockIndex + 1].continuation &&
                       blocks[blockIndex + 1].cells.size() == b.cells.size())
                    ++blockIndex;
                html += L"<tr>";
                for (size_t j = 0; j < b.cells.size(); ++j) {
                    auto &cell = b.cells[j];
                    auto tag = (cell.content ? cell.header : b.header) ? L"th" : L"td";
                    html += L"<" + std::wstring(tag) + L" style=\"text-align:" +
                            (cell.align == 3   ? L"right"
                             : cell.align == 2 ? L"center"
                                               : L"left") +
                            L";vertical-align:" +
                            (cell.verticalAlign == 1   ? L"top"
                             : cell.verticalAlign == 3 ? L"bottom"
                                                       : L"middle") +
                            L"\"";
                    if (cell.width)
                        html +=
                            L" width=\"" + std::to_wstring(cell.width) + (cell.percent ? L"%" : L"") + L"\"";
                    html += L">";
                    if (cell.content)
                        render(*cell.content, depth);
                    else
                        for (size_t part = first; part <= blockIndex; ++part) {
                            auto &row = blocks[part];
                            html += inlineText(row, row.cells[j].start, row.cells[j].length);
                        }
                    html += L"</" + std::wstring(tag) + L">";
                }
                html += L"</tr>";
            } else if (b.kind == Kind::Code) {
                if (!codeOpen) {
                    codeOpen = true;
                    codeIdentity = b.codeStart;
                    codeQuotes = quotes;
                    for (unsigned q = 0; q < quotes; ++q)
                        html += L"<blockquote>";
                    html += L"<pre";
                    if (b.anchor)
                        html += L" id=\"" + escape(*b.anchor) + L"\"";
                    html += L"><code";
                    if (b.language)
                        html += L" class=\"language-" + escape(*b.language) + L"\"";
                    html += L">";
                }
                html += inlineText(b, b.start, b.length);
            } else if (b.kind == Kind::Rule) {
                for (unsigned q = 0; q < quotes; ++q)
                    html += L"<blockquote>";
                html += L"<hr>";
                for (unsigned q = 0; q < quotes; ++q)
                    html += L"</blockquote>";
            } else if (imageBlock) {
                if (!headingPart) {
                    for (unsigned q = 0; q < quotes; ++q)
                        html += L"<blockquote>";
                    html += b.align == 2   ? L"<p style=\"text-align:center\">"
                            : b.align == 3 ? L"<p style=\"text-align:right\">"
                                           : L"<p>";
                }
                if (b.image && b.image->inlineImages)
                    for (auto &image : *b.image->inlineImages) {
                        emitImage(html, image);
                        html += L" ";
                    }
                else
                    emitImage(html, b);
                if (!headingPart) {
                    html += L"</p>";
                    for (unsigned q = 0; q < quotes; ++q)
                        html += L"</blockquote>";
                }
            } else {
                auto tag = b.kind == Kind::Heading
                               ? L"h" + std::to_wstring(std::clamp((unsigned)b.level, 1u, 6u))
                           : b.kind == Kind::Code ? L"pre"
                                                  : L"p";
                if (textTag.empty()) {
                    textTag = tag;
                    textIdentity = b.codeStart;
                    textQuotes = quotes;
                    for (unsigned q = 0; q < quotes; ++q)
                        html += L"<blockquote>";
                    html += L"<" + tag;
                    if (b.anchor)
                        html += L" id=\"" + escape(*b.anchor) + L"\"";
                    if (b.align == 2 || b.align == 3)
                        html +=
                            b.align == 2 ? L" style=\"text-align:center\"" : L" style=\"text-align:right\"";
                    html += L">";
                }
                html += inlineText(b, b.start + markerSize, b.length - markerSize);
            }
        }
        closeText();
        closeCode();
        closeTable();
        containers.finish();
    };
    render(d.blocks, 0);
    html += L"</body></html>";
    return toUtf8(html);
}
} // namespace vm
