#pragma once
#include "document.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace vm {
// DirectWrite reports individual heights as floats. Keep double precision for
// accumulated distances, with one Fenwick entry per small group of blocks.
struct Heights {
    static constexpr size_t group = 32;
    std::vector<float> values;
    std::vector<double> tree;
    void reset(size_t n) {
        values.resize(n);
        tree.assign((n + group - 1) / group + 1, 0);
    }
    template <class Estimate>
    void build(size_t count, Estimate estimate, const std::atomic_bool *cancel = nullptr) {
        reset(count);
        for (size_t i = 1; i < tree.size(); ++i) {
            if (!(i % 64) && cancel && cancel->load())
                return;
            double sum = 0;
            auto stop = std::min(count, i * group);
            for (size_t j = (i - 1) * group; j < stop; ++j) {
                values[j] = (float)estimate(j);
                sum += values[j];
            }
            tree[i] += sum;
            size_t parent = i + (i & (~i + 1));
            if (parent < tree.size())
                tree[parent] += tree[i];
        }
    }
    void set(size_t index, double height) {
        auto updated = (float)height;
        auto delta = (double)updated - values[index];
        values[index] = updated;
        for (size_t i = index / group + 1; i < tree.size(); i += i & (~i + 1))
            tree[i] += delta;
    }
    double before(size_t index) const {
        double sum = 0;
        size_t full = index / group;
        for (size_t i = full; i; i -= i & (~i + 1))
            sum += tree[i];
        for (size_t j = full * group; j < index; ++j)
            sum += values[j];
        return sum;
    }
    double total() const {
        double sum = 0;
        for (size_t i = tree.empty() ? 0 : tree.size() - 1; i; i -= i & (~i + 1))
            sum += tree[i];
        return sum;
    }
    size_t find(double y) const {
        if (values.empty())
            return 0;
        size_t at = 0;
        double sum = 0;
        for (size_t step = std::bit_floor(tree.size()); step; step >>= 1) {
            auto next = at + step;
            if (next < tree.size() && sum + tree[next] <= y) {
                at = next;
                sum += tree[next];
            }
        }
        size_t i = at * group;
        while (i < values.size() && sum + values[i] <= y)
            sum += values[i++];
        return std::min(i, values.size() - 1);
    }
};
struct LayoutSize {
    float available = 0, zoom = 1;
    bool source = false;
    bool operator==(const LayoutSize &) const = default;
    double estimate(const Block &b, std::wstring_view text) const {
        float size = (b.kind == Kind::Heading ? (b.level == 1   ? 34.f
                                                 : b.level == 2 ? 27.f
                                                                : 22.f)
                      : b.kind == Kind::Code  ? 14.f
                                              : 16.f) *
                     zoom;
        if (b.kind == Kind::Rule)
            return 24 * zoom;
        if (b.kind == Kind::Image)
            return 190 * zoom;
        double lines;
        if (source || b.kind == Kind::Code) {
            auto part = text.substr(b.start, b.length);
            lines = (double)std::count(part.begin(), part.end(), L'\n');
            if (part.empty() || part.back() != L'\n')
                ++lines;
            lines = std::max(1., lines);
        } else
            lines =
                std::max(1., std::ceil(b.length * size * .48 / std::max(80.f, available - b.indent * 20)));
        return lines * size * 1.48 + (source ? 0 : 16 * zoom);
    }
};
inline bool sameTextLayout(const Document &a, const Block &oldBlock, const Document &b, const Block &next) {
    if ((oldBlock.kind != Kind::Paragraph && oldBlock.kind != Kind::Heading) || oldBlock.kind != next.kind ||
        oldBlock.image || next.image || oldBlock.continuation != next.continuation ||
        oldBlock.level != next.level || oldBlock.indent != next.indent || oldBlock.quote != next.quote ||
        oldBlock.align != next.align || oldBlock.header != next.header || oldBlock.length != next.length ||
        oldBlock.runs.size() != next.runs.size())
        return false;
    if (std::wstring_view(a.text).substr(oldBlock.start, oldBlock.length) !=
        std::wstring_view(b.text).substr(next.start, next.length))
        return false;
    for (size_t i = 0; i < oldBlock.runs.size(); ++i) {
        auto &x = oldBlock.runs[i], &y = next.runs[i];
        if (x.start - oldBlock.start != y.start - next.start || x.length != y.length || x.style != y.style ||
            x.link != y.link)
            return false;
    }
    return true;
}
} // namespace vm
