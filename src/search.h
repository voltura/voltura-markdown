#pragma once
#include "word-character.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <string_view>
#include <vector>
#include <windows.h>

namespace vm {
struct SearchOptions {
    bool matchCase = false, wholeWord = false;
};
inline bool searchWordCharacter(std::wstring_view text, size_t i) {
    return text[i] == L'_' || wordPart(text, i) != WordPart::Other;
}
struct MatchCount {
    uint64_t total = 0, beforeStart = 0;
};
struct MatchIndex {
    // A dense query uses at most one bit per source unit, independent of how
    // many overlapping matches there are. Only the scrollbar uses samples.
    static constexpr uint32_t markerLimit = 16384;
    std::vector<uint32_t> offsets;
    std::vector<uint32_t> lines;
    std::vector<uint64_t> bits;
    uint32_t totalLines = 1;
    uint32_t length = 0;
    MatchCount count;
    uint32_t sampleStride = 1, lastHit = 0;

    // Jump from an existing result without launching a new scan. Each dense
    // sample is the first hit after the previous sample's coverage ends, so
    // even a gap of millions of characters only costs one short bit scan.
    int seek(uint32_t start, bool backwards) const {
        if (offsets.empty())
            return -1;
        auto next = std::lower_bound(offsets.begin(), offsets.end(), start);
        if (bits.empty()) {
            if (backwards)
                return (int)(next == offsets.begin() ? offsets.back() : *std::prev(next));
            return (int)(next == offsets.end() ? offsets.front() : *next);
        }
        if (backwards) {
            if (next == offsets.begin()) {
                next = offsets.end();
                start = UINT32_MAX;
            }
            auto sample = *std::prev(next);
            auto first = std::min({start, sample + sampleStride, (uint32_t)(bits.size() * 64)}) - 1;
            auto i = first / 64;
            uint64_t word = bits[i] & (UINT64_MAX >> (63 - first % 64));
            while (!word && i > sample / 64)
                word = bits[--i];
            return (int)(i * 64 + 63 - std::countl_zero(word));
        }
        if (next != offsets.begin()) {
            auto end = *std::prev(next) + sampleStride;
            for (size_t i = start / 64; i < bits.size() && i * 64 < end; ++i) {
                uint64_t word = bits[i];
                if (i == start / 64)
                    word &= UINT64_MAX << (start % 64);
                if (word)
                    return (int)(i * 64 + std::countr_zero(word));
            }
        }
        return (int)(next == offsets.end() ? offsets.front() : *next);
    }

    template <class Visitor> void visible(uint32_t from, uint32_t to, Visitor visit) const {
        if (!length || from >= to)
            return;
        uint32_t first = from >= length ? from - length + 1 : 0;
        // Merge overlapping/adjacent highlights into a single draw or TOM call.
        uint32_t begin = 0, end = 0;
        auto hit = [&](uint32_t at) {
            if (at > end && end)
                visit(begin, end);
            if (!end || at > end)
                begin = at;
            end = at + length;
        };
        if (bits.empty()) {
            auto it = std::lower_bound(offsets.begin(), offsets.end(), first);
            for (; it != offsets.end() && *it < to; ++it)
                hit(*it);
        } else {
            for (size_t i = first / 64; i < bits.size() && i * 64 < to; ++i) {
                uint64_t word = bits[i];
                if (i == first / 64)
                    word &= UINT64_MAX << (first % 64);
                if (i == to / 64)
                    word &= (uint64_t(1) << (to % 64)) - 1;
                while (word) {
                    hit((uint32_t)(i * 64 + std::countr_zero(word)));
                    word &= word - 1;
                }
            }
        }
        if (end)
            visit(begin, end);
    }
    template <class Visitor> void markers(Visitor visit) const {
        if (offsets.empty())
            return;
        // On very long sparse documents skip by position rather than by hit
        // count, so isolated results between dense clusters remain visible.
        auto step = (lastHit - offsets.front() + markerLimit - 2) / (markerLimit - 1);
        for (auto it = offsets.begin(); it != offsets.end() && *it < lastHit;) {
            auto at = *it++;
            visit(at);
            if (offsets.size() + (lastHit != offsets.back()) >= markerLimit && it != offsets.end() &&
                *it < at + step)
                it = std::lower_bound(it, offsets.end(), at + step);
        }
        visit(lastHit);
    }
};
inline bool matchesAt(std::wstring_view text, std::wstring_view query, size_t at,
                      SearchOptions options = {}) {
    if (query.empty() || at >= text.size() || query.size() > text.size() - at)
        return false;
    auto first = text[at], wanted = query.front();
    // Reject the common ASCII mismatch without calling Windows per character.
    // Leave Unicode folding and all word boundaries to the Windows routines.
    if (first < 128 && wanted < 128 && first != wanted &&
        (options.matchCase || (first ^ wanted) != 32 || (first | 32) < 'a' || (first | 32) > 'z'))
        return false;
    return ((query.size() == 1 && first < 128 && wanted < 128) ||
            CompareStringOrdinal(text.data() + at, (int)query.size(), query.data(), (int)query.size(),
                                 !options.matchCase) == CSTR_EQUAL) &&
           (!options.wholeWord ||
            ((!at || !searchWordCharacter(text, at - 1)) &&
             (at + query.size() == text.size() || !searchWordCharacter(text, at + query.size()))));
}
inline int findMatch(std::wstring_view text, std::wstring_view query, size_t start, bool backwards,
                     const std::atomic_bool &cancel, SearchOptions options = {}) {
    if (query.empty())
        return -1;
    start = std::min(start, text.size());
    for (int pass = 0; pass < 2 && !cancel.load(); ++pass) {
        size_t begin = backwards ? (pass ? text.size() : start) : (pass ? 0 : start);
        size_t end = backwards ? (pass ? start : 0) : (pass ? start : text.size());
        for (size_t i = begin; backwards ? i > end : i < end;) {
            size_t at = backwards ? --i : i++;
            if ((at & 4095) == 0 && cancel.load())
                return -1;
            if (matchesAt(text, query, at, options))
                return (int)at;
        }
    }
    return -1;
}
inline MatchIndex indexMatches(std::wstring_view text, std::wstring_view query,
                               const std::atomic_bool &cancel, SearchOptions options = {}, size_t start = 0) {
    MatchIndex result;
    result.length = (uint32_t)query.size();
    if (query.empty())
        return result;
    const auto denseAt = std::clamp<size_t>(text.size() / 32, 65536, 1024 * 1024);
    const auto step = result.sampleStride = (uint32_t)(text.size() / MatchIndex::markerLimit + 1);
    uint32_t lineStride = 1, lastLine = 0;
    auto remember = [&](uint32_t at) {
        result.bits[at / 64] |= uint64_t(1) << (at % 64);
        if (result.offsets.empty() || at - result.offsets.back() >= step)
            result.offsets.push_back(at);
    };
    for (size_t i = 0; i < text.size(); ++i) {
        if ((i & 4095) == 0 && cancel.load())
            return {};
        if (matchesAt(text, query, i, options)) {
            ++result.count.total;
            result.count.beforeStart += i < start;
            if (result.offsets.size() == denseAt && result.bits.empty()) {
                result.bits.resize((text.size() + 63) / 64);
                auto sparse = std::move(result.offsets);
                result.offsets.clear();
                result.offsets.reserve(MatchIndex::markerLimit);
                for (auto at : sparse)
                    remember(at);
            }
            if (result.bits.empty())
                result.offsets.push_back((uint32_t)i);
            else
                remember((uint32_t)i);
            result.lastHit = (uint32_t)i;
            lastLine = result.totalLines - 1;
            // Keep the editor's samples in line units. Byte/character spacing
            // would suppress whole screens of hits following a very long line.
            auto &lines = result.lines;
            while (lines.size() == MatchIndex::markerLimit - 1 && lastLine - lines.back() >= lineStride) {
                lineStride *= 2;
                size_t used = 1;
                for (auto line : lines)
                    if (line - lines[used - 1] >= lineStride)
                        lines[used++] = line;
                lines.resize(used);
            }
            if (lines.empty() || lastLine - lines.back() >= lineStride)
                lines.push_back(lastLine);
        }
        if (text[i] == L'\n' || (text[i] == L'\r' && (i + 1 == text.size() || text[i + 1] != L'\n')))
            ++result.totalLines;
    }
    if (!result.lines.empty() && result.lines.back() != lastLine)
        result.lines.push_back(lastLine);
    return result;
}
inline MatchCount countMatches(std::wstring_view text, std::wstring_view query, size_t start,
                               const std::atomic_bool &cancel, SearchOptions options = {}) {
    MatchCount result;
    if (query.empty())
        return result;
    for (size_t i = 0; i < text.size(); ++i) {
        if ((i & 4095) == 0 && cancel.load())
            break;
        if (matchesAt(text, query, i, options)) {
            ++result.total;
            if (i < start)
                ++result.beforeStart;
        }
    }
    return result;
}
} // namespace vm
