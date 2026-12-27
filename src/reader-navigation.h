#pragma once
#include "document.h"
#include <algorithm>
#include <array>
#include <optional>

namespace vm {
// Keep short samples, never a reference to an old document. Looking for the
// samples after a reload is work for the loader, not the input thread.
struct ReadingMark {
    size_t block = 0;
    double within = 0;
    float horizontal = 0;
    bool source = false;
    std::array<std::wstring, 3> samples;
    static std::wstring_view sample(const Blocks &blocks, std::wstring_view text, size_t i) {
        if (i >= blocks.size() || blocks[i].start >= text.size())
            return {};
        return text.substr(blocks[i].start, std::min(96u, blocks[i].length));
    }
    void capture(const Blocks &blocks, std::wstring_view text) {
        for (size_t j = 0; j < samples.size(); ++j)
            samples[j] = sample(blocks, text, block + j - 1);
    }
    size_t resolve(const Blocks &blocks, std::wstring_view text, const std::atomic_bool *cancel = nullptr,
                   size_t radius = SIZE_MAX) const {
        if (blocks.empty())
            return 0;
        size_t origin = std::min(block, blocks.size() - 1), best = origin;
        unsigned score = 0;
        auto inspect = [&](size_t i) {
            unsigned weight = 0;
            auto same = [&](size_t j) {
                return !samples[j].empty() && samples[j] == sample(blocks, text, i + j - 1);
            };
            if (same(1))
                weight += 4;
            if (same(0))
                weight += 1;
            if (same(2))
                weight += 1;
            if (weight > score) {
                score = weight;
                best = i;
            }
        };
        auto wanted = (samples[1].empty() ? 0u : 4u) + !samples[0].empty() + !samples[2].empty();
        auto limit = std::min(radius, std::max(origin, blocks.size() - 1 - origin));
        for (size_t distance = 0; distance <= limit && score < wanted; ++distance) {
            if (!(distance % 1024) && cancel && cancel->load())
                break;
            if (distance + origin < blocks.size())
                inspect(origin + distance);
            if (distance && distance <= origin)
                inspect(origin - distance);
            // Once at the right paragraph, look nearby for a better duplicate.
            if (score >= 4)
                limit = std::min(limit, distance + 128);
        }
        return best;
    }
};
class ReadingHistory {
    std::vector<ReadingMark> past, future;
    static void push(std::vector<ReadingMark> &stack, ReadingMark mark) {
        if (stack.size() == 64)
            stack.erase(stack.begin());
        stack.push_back(std::move(mark));
    }

  public:
    void remember(ReadingMark mark) {
        push(past, std::move(mark));
        future.clear();
    }
    bool available(bool forward) const {
        return !(forward ? future : past).empty();
    }
    std::optional<ReadingMark> step(bool forward, ReadingMark current) {
        auto &from = forward ? future : past;
        if (from.empty())
            return {};
        push(forward ? past : future, std::move(current));
        auto mark = std::move(from.back());
        from.pop_back();
        return mark;
    }
};
// Build on the first keyboard link request only. Table continuation rows can
// interleave the runs of two different cells in layout order.
struct DocumentLinks {
    std::weak_ptr<const Document> snapshot;
    std::vector<const Run *> runs;
    std::pair<const Run *, const Run *> find(const std::shared_ptr<Document> &doc, uint32_t from,
                                             bool previous) {
        if (snapshot.lock() != doc) {
            runs.clear();
            for (const auto &block : doc->blocks)
                for (const auto &run : block.runs)
                    if (!run.link.empty())
                        runs.push_back(&run);
            auto earlier = [](const Run *a, const Run *b) { return a->start < b->start; };
            if (!std::is_sorted(runs.begin(), runs.end(), earlier))
                std::stable_sort(runs.begin(), runs.end(), earlier);
            snapshot = doc;
        }
        if (runs.empty())
            return {};
        auto it = std::lower_bound(runs.begin(), runs.end(), from,
                                   [](const Run *r, uint32_t at) { return r->start < at; });
        if (previous)
            it = (it == runs.begin() ? runs.end() : it) - 1;
        else if (it == runs.end())
            it = runs.begin();
        auto first = it, last = it;
        while (first != runs.begin() && first[-1]->linkId == (*it)->linkId)
            --first;
        while (last + 1 != runs.end() && last[1]->linkId == (*it)->linkId)
            ++last;
        return {*first, *last};
    }
};
struct DocumentOutline {
    std::weak_ptr<const Document> snapshot;
    std::vector<const Block *> headings, anchors;
    const std::vector<const Block *> &get(const std::shared_ptr<Document> &doc) {
        if (!doc || snapshot.lock() != doc) {
            headings.clear();
            anchors.clear();
            if (!doc) {
                snapshot.reset();
                return headings;
            }
            visitBlocks(doc->blocks, [&](const Block &b) {
                if (b.anchor)
                    anchors.push_back(&b);
                if (b.kind == Kind::Heading && !b.continuation)
                    headings.push_back(&b);
                return true;
            });
            // Footer reordering and nested cells may change traversal order.
            auto earlier = [](const Block *a, const Block *b) { return a->start < b->start; };
            if (!std::is_sorted(headings.begin(), headings.end(), earlier))
                std::stable_sort(headings.begin(), headings.end(), earlier);
            snapshot = doc;
        }
        return headings;
    }
};
} // namespace vm
