#pragma once
#include "document.h"
#include <algorithm>
#include <dwrite.h>
#include <unordered_set>
#include <wrl/client.h>

namespace vm {
struct CodeView {
    std::unordered_set<uint32_t> folded;
    std::weak_ptr<const Document> snapshot;
    bool collapsed(const Block &b) const {
        return !folded.empty() && folded.contains(b.codeStart);
    }
    void attach(const std::shared_ptr<Document> &doc) {
        if (snapshot.lock() != doc) {
            folded.clear();
            snapshot = doc;
        }
    }
    static size_t first(const Blocks &blocks, size_t index) {
        auto start = blocks[index].codeStart;
        return blocks[index].continuation ? blockAtPosition(blocks, start) : index;
    }
    static Microsoft::WRL::ComPtr<IDWriteTextLayout> lineNumbers(IDWriteFactory *write,
                                                                 IDWriteTextLayout *layout,
                                                                 std::wstring_view text, const Block &block,
                                                                 float width, float font) {
        UINT32 count = 0;
        layout->GetLineMetrics(nullptr, 0, &count);
        if (!count)
            return {};
        std::vector<DWRITE_LINE_METRICS> lines(count);
        if (FAILED(layout->GetLineMetrics(lines.data(), count, &count)))
            return {};
        // Number logical lines once. Soft wraps and the second piece of a
        // bounded long line leave the gutter empty.
        std::wstring numbers;
        auto number = std::max(1, block.ordinal);
        bool show = !block.continuation || !block.start || text[block.start - 1] == L'\n';
        for (auto &line : lines) {
            if (show && line.length)
                numbers += std::to_wstring(number);
            numbers += L'\n';
            show = line.newlineLength != 0;
            number += show;
        }
        Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> result;
        if (FAILED(write->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                           DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font * .86f,
                                           L"", &format)))
            return {};
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, font * 1.5f, font * 1.16f);
        write->CreateTextLayout(numbers.data(), (UINT32)numbers.size(), format.Get(), width, 10000000.f,
                                &result);
        return result;
    }
};
} // namespace vm
