#include "editor-tools.h"
#include "md4c.h"
#include <algorithm>
#include <exception>

namespace vm {
namespace {
struct Row {
    std::wstring prefix;
    std::vector<std::wstring> cells;
};
size_t utf16Size(std::string_view text) {
    return text.empty() ? 0
                        : (size_t)MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
}

// Ask the same parser that renders the document for its actual cell boundaries.
// In particular, pipes in HTML attributes, code spans and links are not separators.
struct TableAtCaret {
    std::string_view bytes;
    size_t caret, caretLine, caretEnd;
    size_t start = 0, end = 0;
    size_t active = SIZE_MAX, column = 0, withinCell = 0;
    MD_BLOCK_TABLE_DETAIL table{};
    std::vector<Row> rows;
    std::string_view paragraph;
    std::exception_ptr error;
    bool collecting = false, rejected = false;

    TableAtCaret(std::string_view text, size_t position)
        : bytes(text), caret(position), caretLine(lineStart(caret)), caretEnd(lineEnd(caret)) {}
    size_t lineStart(size_t at) const {
        return at ? bytes.rfind('\n', at - 1) + 1 : 0;
    }
    size_t lineEnd(size_t at) const {
        return std::min(bytes.find('\n', at), bytes.size());
    }
    bool contains(size_t first, size_t last) const {
        return caretLine <= last && caretEnd >= first;
    }
    Row &beginRow(size_t first, size_t last) {
        auto line = lineStart(first);
        auto raw = bytes.substr(line, lineEnd(last) - line);
        if (raw.size() > 32768 && utf16Size(raw) > 32768)
            rejected = true;
        if (caretLine == line)
            active = rows.size();
        auto &row = rows.emplace_back();
        row.prefix = fromUtf8(bytes.substr(line, first - line));
        return row;
    }
    void cell(Row &row, size_t first, size_t last) {
        auto raw = bytes.substr(first, last - first);
        auto left = std::min(raw.find_first_not_of(" \t\r"), raw.size());
        auto value = raw.substr(left);
        value = value.substr(0, value.find_last_not_of(" \t\r") + 1);
        if (active == rows.size() - 1 && caret >= first) {
            column = row.cells.size();
            withinCell = caret <= first + left ? 0 : utf16Size(value.substr(0, caret - first - left));
        }
        row.cells.push_back(fromUtf8(value));
    }
    void delimiter() {
        size_t first = table.delimiter_begin, last = table.delimiter_end;
        auto &row = beginRow(first, last);
        if (rejected)
            return;
        if (first < last && bytes[first] == '|')
            ++first;
        while (first < last) {
            auto pipe = std::min(bytes.find('|', first), last);
            cell(row, first, pipe);
            first = pipe + 1;
        }
        if (row.cells.size() != table.col_count)
            rejected = true;
    }
    int enter(MD_BLOCKTYPE type, void *detail) {
        auto rememberParagraph = [&](const auto &p) {
            if (contains(p.source_begin, p.source_end))
                paragraph = bytes.substr(lineStart(p.source_begin),
                                         lineEnd(p.source_end) - lineStart(p.source_begin));
        };
        if (type == MD_BLOCK_P)
            rememberParagraph(*static_cast<MD_BLOCK_P_DETAIL *>(detail));
        if (type == MD_BLOCK_H && static_cast<MD_BLOCK_H_DETAIL *>(detail)->is_setext)
            rememberParagraph(*static_cast<MD_BLOCK_H_DETAIL *>(detail));
        if (type == MD_BLOCK_TABLE) {
            auto &t = *static_cast<MD_BLOCK_TABLE_DETAIL *>(detail);
            collecting = contains(t.source_begin, t.source_end);
            if (collecting) {
                table = t;
                start = lineStart(t.source_begin);
                end = std::min(lineEnd(t.source_end) + 1, bytes.size());
                rejected =
                    !t.col_count || t.col_count > 256 || t.body_row_count > 9998 ||
                    end - start > 4 * 1024 * 1024 ||
                    (end - start > 1024 * 1024 && utf16Size(bytes.substr(start, end - start)) > 1024 * 1024);
            }
        }
        if (type == MD_BLOCK_TR && collecting && !rejected) {
            auto &tr = *static_cast<MD_BLOCK_TR_DETAIL *>(detail);
            // Never drop extra cells that the renderer would silently omit.
            if (tr.count > table.col_count) {
                rejected = true;
                return 1;
            }
            auto &row = beginRow(tr.source_begin, tr.source_end);
            if (rejected)
                return 1;
            for (unsigned i = 0; i < tr.count; ++i)
                cell(row, tr.bounds[i], tr.bounds[i + 1] - 1);
            row.cells.resize(table.col_count);
            if (rows.size() == 1)
                delimiter();
        }
        return rejected;
    }
    void collect() {
        MD_PARSER parser{};
        parser.flags = MD_DIALECT_GITHUB;
        parser.enter_block = [](MD_BLOCKTYPE type, void *detail, void *data) {
            auto &self = *static_cast<TableAtCaret *>(data);
            try {
                return self.enter(type, detail);
            } catch (...) {
                self.error = std::current_exception();
                return 1;
            }
        };
        parser.leave_block = [](MD_BLOCKTYPE type, void *, void *data) {
            if (type == MD_BLOCK_TABLE)
                static_cast<TableAtCaret *>(data)->collecting = false;
            return 0;
        };
        parser.enter_span = parser.leave_span = [](MD_SPANTYPE, void *, void *) { return 0; };
        parser.text = [](MD_TEXTTYPE, const char *, MD_SIZE, void *) { return 0; };
        if (md_parse(bytes.data(), (MD_SIZE)bytes.size(), &parser, this) != 0)
            rejected = true;
        if (error)
            std::rethrow_exception(error);
    }

    // A user typing a table immediately after prose can still invoke the
    // commands. Retry only within a real paragraph, never a literal block.
    void adjacentHeader() {
        if (paragraph.empty() || paragraph.size() > 4 * 1024 * 1024)
            return;
        auto base = (size_t)(paragraph.data() - bytes.data());
        size_t previous = 0;
        for (size_t at = 0; at < paragraph.size();) {
            auto last = std::min(paragraph.find('\n', at), paragraph.size());
            auto line = paragraph.substr(at, last - at);
            if (previous && line.find('|') != line.npos && line.find('-') != line.npos &&
                line.find_first_not_of(" \t\r|:-") == line.npos && caret >= base + previous) {
                auto offset = base + previous;
                TableAtCaret retry{bytes.substr(offset), caret - offset};
                retry.collect();
                if (retry.rejected || retry.rows.empty() || retry.start)
                    return;
                *this = std::move(retry);
                return;
            }
            previous = at;
            at = last + 1;
        }
    }
};
} // namespace

std::optional<TextEdit> editTable(std::wstring_view source, size_t caret, TableAction action) {
    caret = std::min(caret, source.size());
    if (caret && caret < source.size() && IS_LOW_SURROGATE(source[caret]) &&
        IS_HIGH_SURROGATE(source[caret - 1]))
        --caret;
    auto bytes = toUtf8(source);
    auto byte =
        caret ? WideCharToMultiByte(CP_UTF8, 0, source.data(), (int)caret, nullptr, 0, nullptr, nullptr) : 0;
    TableAtCaret selection{bytes, (size_t)byte};
    selection.collect();
    if (!selection.rejected && selection.rows.empty())
        selection.adjacentHeader();
    auto &rows = selection.rows;
    if (selection.rejected || rows.size() < 2 || selection.active >= rows.size())
        return {};
    auto column = selection.column;
    auto active = selection.active;
    size_t cols = selection.table.col_count;
    switch (action) {
    case TableAction::AddRow: {
        Row row{rows[1].prefix, std::vector<std::wstring>(cols, L"Cell")};
        rows.insert(rows.begin() + std::max<size_t>(2, active + 1), std::move(row));
        break;
    }
    case TableAction::DeleteRow:
        if (active < 2)
            return {};
        rows.erase(rows.begin() + active);
        active = std::min(active, rows.size() - 1);
        break;
    case TableAction::AddColumn:
        if (cols == 256)
            return {};
        for (size_t i = 0; i < rows.size(); ++i)
            rows[i].cells.insert(rows[i].cells.begin() + column + 1, i == 1 ? L"---" : L"Cell");
        break;
    case TableAction::DeleteColumn:
        if (cols == 1)
            return {};
        for (auto &row : rows)
            row.cells.erase(row.cells.begin() + column);
        column = std::min(column, cols - 2);
        break;
    default:
        rows[1].cells[column] = action == TableAction::Left     ? L":---"
                                : action == TableAction::Center ? L":---:"
                                                                : L"---:";
    }
    auto raw = selection.bytes.substr(selection.start, selection.end - selection.start);
    TextEdit edit{caret - utf16Size(raw.substr(0, selection.caret - selection.start)), utf16Size(raw)};
    for (size_t i = 0; i < rows.size(); ++i) {
        auto &row = rows[i];
        edit.replacement += row.prefix + L"|";
        for (size_t j = 0; j < row.cells.size(); ++j) {
            auto &cell = row.cells[j];
            if (i == active && j == column) {
                auto offset = std::min(selection.withinCell, cell.size());
                if (offset && offset < cell.size() && IS_LOW_SURROGATE(cell[offset]))
                    --offset;
                edit.selection = edit.replacement.size() + 1 + offset;
            }
            edit.replacement += L" " + cell + L" |";
        }
        if (i + 1 < rows.size() || raw.ends_with('\n'))
            edit.replacement += L'\n';
    }
    return edit;
}
} // namespace vm
