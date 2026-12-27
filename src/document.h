#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

namespace vm {
enum class Kind : uint8_t { Paragraph, Heading, Code, Rule, Table, Image };
enum Style : unsigned {
    Bold = 1,
    Italic = 2,
    Mono = 4,
    Strike = 8,
    Underline = 16,
    Keycap = 32,
    Subscript = 64,
    Superscript = 128,
    Small = 256
};
struct Run {
    uint32_t start = 0, length = 0;
    unsigned style = 0;
    // Consecutive links may have the same URL. One link may span several styles.
    uint32_t linkId = 0;
    // Refers to Document::strings. The document owns its blocks and link text.
    std::wstring_view link;
};
struct Block;
using Blocks = std::vector<Block>;
struct Cell {
    uint32_t start = 0, length = 0;
    int align = 0;
    unsigned width = 0;
    bool percent = false;
    uint8_t verticalAlign = 2;
    bool header = false;
    uint16_t colSpan = 1, rowSpan = 1;
    uint32_t row = 0, column = 0, rows = 1;
    std::shared_ptr<Blocks> content;
};
// Only table rows allocate cell storage. Empty iteration never allocates.
class CellList {
    std::unique_ptr<std::vector<Cell>> values;
    std::span<Cell> view() {
        return values ? std::span<Cell>(*values) : std::span<Cell>{};
    }
    std::span<const Cell> view() const {
        return values ? std::span<const Cell>(*values) : std::span<const Cell>{};
    }

  public:
    auto begin() {
        return view().begin();
    }
    auto end() {
        return view().end();
    }
    auto begin() const {
        return view().begin();
    }
    auto end() const {
        return view().end();
    }
    bool empty() const {
        return !values || values->empty();
    }
    size_t size() const {
        return values ? values->size() : 0;
    }
    Cell &operator[](size_t i) {
        return (*values)[i];
    }
    const Cell &operator[](size_t i) const {
        return (*values)[i];
    }
    Cell &front() {
        return values->front();
    }
    const Cell &front() const {
        return values->front();
    }
    Cell &back() {
        return values->back();
    }
    const Cell &back() const {
        return values->back();
    }
    void push_back(Cell cell) {
        if (!values)
            values = std::make_unique<std::vector<Cell>>();
        values->push_back(std::move(cell));
    }
};
enum class TableSection : uint8_t { Body, Head, Foot };
struct TableRowGroup {
    uint32_t first = 0, rows = 0;
    TableSection section = TableSection::Body;
    uint32_t identity = 0;
};
struct TableColumn {
    float pixels = 0, percent = 0, minimum = 0;
};
struct MarkdownGrid {
    struct Width {
        float minimum = 52, preferred = 60;
    };
    uint32_t start = 0;
    unsigned samples = 0;
    std::vector<Width> widths;
};
struct TableModel {
    uint32_t rows = 0, columns = 0;
    bool overlap = false;
    // Bands share column constraints and logical row-group identities. A band
    // ends only where no rowspan crosses the boundary.
    uint32_t rowOffset = 0;
    bool continued = false, continues = false;
    std::shared_ptr<std::vector<TableColumn>> tracks;
    std::shared_ptr<std::vector<TableColumn>> declaredColumns;
    std::vector<TableRowGroup> groups;
    std::shared_ptr<Blocks> captions;
};
struct ImageReference {
    std::wstring url;
    uint32_t width = 0, height = 0;
    std::wstring lightUrl, darkUrl;
    uint64_t inlineGroup = 0;
    std::unique_ptr<Blocks> inlineImages;
    // Small explicitly sized icons share a text layout with the surrounding prose.
    std::unique_ptr<Blocks> icons;
    const std::wstring &source(bool dark) const {
        const auto &selected = dark ? darkUrl : lightUrl;
        return selected.empty() ? url : selected;
    }
};
enum class Alert : uint8_t { None, Note, Tip, Important, Warning, Caution };
struct TaskAnchor {
    uint32_t rendered, source;
};
struct Block {
    Kind kind = Kind::Paragraph;
    uint8_t level : 4 = 0;
    Alert alert : 4 = Alert::None;
    uint8_t align = 0;
    bool continuation : 1 = false;
    bool header : 1 = false;
    bool markdownTable : 1 = false;
    bool listItem : 1 = false;
    bool ordered : 1 = false;
    bool firstItem : 1 = false;
    bool task : 1 = false;
    bool alertTitle : 1 = false;
    uint32_t start = 0, length = 0;
    uint16_t indent = 0, quote = 0;
    int32_t ordinal = 0;
    // Shared identity for bounded pieces of one fenced/indented code block.
    uint32_t codeStart = 0;
    std::vector<Run> runs;
    CellList cells;
    std::unique_ptr<TableModel> table;
    // Most blocks have no metadata; keep their hot record compact.
    std::unique_ptr<ImageReference> image;
    const std::wstring *language = nullptr;
    std::unique_ptr<std::wstring> anchor;
};
struct Document {
    std::wstring text;
    // Search and statistics workers retain a specific immutable revision. The
    // UI thread can adopt the exact on-disk line endings after a successful
    // save without invalidating those snapshots or rebuilding the layout.
    std::shared_ptr<const std::wstring> sourceBuffer;
    const std::wstring &source() const {
        static const std::wstring empty;
        return sourceBuffer ? *sourceBuffer : empty;
    }
    // Node addresses survive both rehashing and moving the document.
    std::unordered_set<std::wstring> strings;
    // Only headings whose visible label differs from the first layout block.
    std::unordered_map<uint32_t, std::wstring> headingLabels;
    std::wstring_view headingLabel(const Block &b) const {
        auto label = headingLabels.find(b.start);
        if (label != headingLabels.end())
            return label->second;
        return std::wstring_view(text).substr(b.start, b.length);
    }
    Blocks blocks;
    // Optional UTF-16 source anchors, collected only for editable previews.
    std::vector<uint32_t> sourceStarts;
    std::vector<TaskAnchor> tasks;
    std::vector<MarkdownGrid> markdownGrids;
    uint32_t sourceMapLength = 0;
    std::filesystem::path path;
    std::wstring encoding;
    bool plainSource = false;
#ifdef VMD_TESTING
    double readMs = 0, parseMs = 0;
#endif
};
// Visit semantic blocks, including table children. Return false to stop early.
template <class Visitor> bool visitBlocks(const Blocks &blocks, const Visitor &visit) {
    for (const auto &block : blocks) {
        if (!visit(block))
            return false;
        if (block.table && block.table->captions && !visitBlocks(*block.table->captions, visit))
            return false;
        for (const auto &cell : block.cells)
            if (cell.content && !visitBlocks(*cell.content, visit))
                return false;
    }
    return true;
}
std::wstring fromUtf8(std::string_view s);
std::string toUtf8(std::wstring_view s);
std::wstring decode(std::string_view bytes, std::wstring *encoding = nullptr);
struct ParseListener;
Document parse(std::wstring source, const std::atomic_bool *cancel = nullptr, unsigned flags = 0xffffffff,
               bool sourceMap = false, ParseListener *listener = nullptr);
struct FileStamp;
Document loadSource(const std::filesystem::path &path, const std::atomic_bool *cancel = nullptr,
                    FileStamp *stamp = nullptr);
Document load(const std::filesystem::path &path, const std::atomic_bool *cancel = nullptr,
              FileStamp *stamp = nullptr);
size_t blockAtPosition(const Blocks &blocks, uint32_t position);
Blocks sourceBlocks(std::wstring_view source);
std::wstring entity(std::wstring_view text, const std::atomic_bool *cancel = nullptr);
} // namespace vm
