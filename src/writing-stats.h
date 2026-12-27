#pragma once
#include "edit.h"
#include "line-endings.h"
#include "word-character.h"
#include <algorithm>
#include <cwctype>

namespace vm {
struct WritingStats {
    size_t words = 0, characters = 0, lines = 1;
    size_t selectedWords = 0, selectedCharacters = 0, line = 1, column = 1;
};
// Count source characters as Unicode scalars, retaining UTF-16 for Rich Edit
// offsets. Punctuation used for Markdown formatting does not count as a word.
inline WritingStats writingStats(std::wstring_view text, size_t from, size_t to,
                                 const std::atomic_bool &cancel) {
    WritingStats result;
    bool inWord = false, inSelection = false;
    for (size_t i = 0; i < text.size(); ++i) {
        if (!(i & 4095) && cancel.load())
            return {};
        wchar_t c = text[i];
        if (IS_LOW_SURROGATE(c) && i && IS_HIGH_SURROGATE(text[i - 1]))
            continue;
        ++result.characters;
        auto part = wordPart(text, i);
        bool base = part == WordPart::LetterOrDigit;
        bool join = false;
        if (inWord && !base) {
            if (c == L'\'' || c == L'’' || c == L'-')
                join = i + 1 < text.size() && wordPart(text, i + 1) == WordPart::LetterOrDigit;
            else
                join = part == WordPart::Mark;
        }
        if (base && !inWord)
            ++result.words;
        inWord = base || join;
        if (i >= from && i < to) {
            ++result.selectedCharacters;
            if (base && !inSelection)
                ++result.selectedWords;
            // A connector can extend a selected word but cannot start one.
            inSelection = base || (inSelection && join);
        }
        if (c == L'\n')
            ++result.lines;
        if (i < from) {
            if (c == L'\n') {
                ++result.line;
                result.column = 1;
            } else
                ++result.column;
        }
    }
    return result;
}
inline std::wstring writingSummary(std::wstring_view text, size_t from, size_t to,
                                   const FileBaseline &baseline, const std::atomic_bool &cancel) {
    auto stats = writingStats(text, from, to, cancel);
    if (cancel.load())
        return {};
    auto numbers = [](size_t words, size_t characters) {
        return std::to_wstring(words) + (words == 1 ? L" word" : L" words") + L"   ·   " +
               std::to_wstring(characters) + (characters == 1 ? L" character" : L" characters");
    };
    auto summary = L"Markdown source\n" + numbers(stats.words, stats.characters) + L"   ·   " +
                   std::to_wstring(stats.lines) + (stats.lines == 1 ? L" line" : L" lines");
    if (from != to)
        summary += L"\n\nSelection\n" + numbers(stats.selectedWords, stats.selectedCharacters);
    summary += L"\n\nLine " + std::to_wstring(stats.line) + L"   ·   Column " + std::to_wstring(stats.column);
    if (baseline.exists) {
        std::wstring encoding;
        auto raw = decode(baseline.bytes, &encoding);
        if (baseline.bytes.starts_with("\xef\xbb\xbf"))
            encoding += L" with BOM";
        summary += L"\n\nSaved file\n" + encoding + L"   ·   " + LineEndings(raw).label() + L"   ·   " +
                   std::to_wstring(baseline.bytes.size()) + L" bytes";
    } else
        summary += L"\n\nNew file   ·   UTF-8   ·   CRLF";
    return summary;
}
} // namespace vm
