// The canvas owns DirectWrite layouts. Only inspect the visible set in response
// to UI Automation requests. No parallel document, HWND per link or offscreen layout.
AccessibleFrame App::accessibleFrame() {
    if (!doc)
        return {};
    return {doc, text(), &blocks(), anchor, caret, source || doc->plainSource};
}
std::pair<uint32_t, uint32_t> App::visibleText() {
    if (!doc || blocks().empty() || heights.values.empty() || !device())
        return {};
    auto i = heights.find(scroll), j = heights.find(scroll + std::max(0.f, height - top - bottom - 1));
    auto &first = blocks()[i], &last = blocks()[j];
    auto begin = first.start, end = last.start + last.length;
    if (first.kind != Kind::Table && heights.before(i) < scroll)
        begin = hit(0, top + .5f);
    if (last.kind != Kind::Table && heights.before(j + 1) > scroll + height - top - bottom)
        end = hit(width - 1, height - bottom - .5f);
    return {begin, std::max(begin, end)};
}
uint32_t App::textAtPoint(POINT point) {
    if (!doc || !device() || !ScreenToClient(canvas, &point))
        return 0;
    return hit(point.x / scale(), top + point.y / scale());
}
void App::selectText(uint32_t begin, uint32_t end) {
    focusOnLink = false;
    anchor = begin;
    caret = end;
    searchMatch = false;
    invalidate();
}
void App::showText(uint32_t at, bool alignTop) {
    if (!doc || blocks().empty() || !device())
        return;
    // A block can span many screens. Align the actual line requested by
    // the accessibility client, even when it is in the middle of a block.
    jump(at, false, !alignTop);
    invalidate();
}
std::vector<double> App::textBounds(uint32_t from, uint32_t to) {
    std::vector<double> result;
    if (!doc || blocks().empty() || from >= to || !device())
        return result;
    POINT origin{};
    ClientToScreen(canvas, &origin);
    auto emit = [&](float x, float y, float w, float h) {
        float l = std::max(0.f, x), t = std::max(0.f, y);
        float r = std::min(width, x + w), b = std::min(height - top - bottom, y + h);
        if (r > l && b > t)
            result.insert(result.end(), {origin.x + scale() * l, origin.y + scale() * t, scale() * (r - l),
                                         scale() * (b - t)});
    };
    for (size_t i = heights.find(scroll); i < blocks().size(); ++i) {
        float y = (float)(heights.before(i) - scroll);
        if (y >= height - top - bottom || blocks()[i].start >= to)
            break;
        if (blocks()[i].start + blocks()[i].length <= from)
            continue;
        for (auto &p : layout(i).parts) {
            auto a = std::max(p.start, from), b = std::min(p.start + p.length, to);
            if (a >= b)
                continue;
            if (!p.layout) {
                emit(documentLeft() + p.x, y + p.y, p.width, p.height);
                continue;
            }
            UINT32 count = 0;
            p.layout->HitTestTextRange(a - p.start, b - a, 0, 0, nullptr, 0, &count);
            if (!count)
                continue;
            std::vector<DWRITE_HIT_TEST_METRICS> metrics(count);
            if (SUCCEEDED(p.layout->HitTestTextRange(a - p.start, b - a, documentLeft() + p.x, y + p.y,
                                                     metrics.data(), count, &count)))
                for (auto &r : metrics)
                    emit(r.left, r.top, r.width, r.height);
        }
    }
    return result;
}
void App::selectLink(bool previous) {
    if (blocks().empty() || !device())
        return;
    auto visible = visibleText();
    auto begin = focusOnLink ? (previous ? anchor : caret) : (previous ? visible.second : visible.first);
    auto index = blockAtPosition(blocks(), begin);
    for (size_t n = 0; n <= blocks().size(); ++n) {
        auto &runs = blocks()[index].runs;
        for (size_t j = 0; j < runs.size(); ++j) {
            auto &run = runs[previous ? runs.size() - 1 - j : j];
            if (run.link.empty() || (!n && (previous ? run.start >= begin : run.start < begin)))
                continue;
            searchMatch = false;
            anchor = run.start;
            caret = run.start + run.length;
            focusOnLink = true;
            if (anchor < visible.first || caret > visible.second)
                jump(anchor, true);
            hoverLink(std::wstring(run.link));
            invalidate();
            return;
        }
        index = previous ? (index ? index - 1 : blocks().size() - 1) : (index + 1) % blocks().size();
    }
    notice = L"No links in this document.";
    invalidate();
}

size_t App::visibleCode() {
    if (!doc || source || blocks().empty())
        return SIZE_MAX;
    for (size_t i = heights.find(scroll);
         i < blocks().size() && heights.before(i) < scroll + height - top - bottom; ++i)
        if (blocks()[i].kind == Kind::Code)
            return CodeView::first(blocks(), i);
    return SIZE_MAX;
}
void App::changeCodeDisplay(unsigned action, size_t index) {
    if (!doc || source || blocks().empty())
        return;
    if (action == 3 && (index >= blocks().size() || blocks()[index].kind != Kind::Code))
        return;
    size_t at = heights.find(scroll);
    double within = scroll - heights.before(at);
    stopScrolling();
    if (action == 3) {
        if (reflow) {
            reflow->cancel = true;
            reflow.reset();
        }
        index = CodeView::first(blocks(), index);
        auto &code = blocks()[index];
        if (!codeView.folded.erase(code.codeStart))
            codeView.folded.insert(code.codeStart);
        if (blocks()[at].kind == Kind::Code && blocks()[at].codeStart == code.codeStart) {
            at = index;
            within = 0;
        }
        for (size_t i = index;; ++i) {
            heights.set(i, estimate(blocks()[i]));
            if (!codeContinues(i))
                break;
        }
    } else if (action == 4)
        prefs.wrapCode = !prefs.wrapCode;
    else if (action == 5)
        prefs.numberCode = !prefs.numberCode;
    // Invalidate only the affected layouts. Prose and tables stay measured.
    maxWidth = 0;
    for (auto it = cache.begin(); it != cache.end();) {
        auto &b = blocks()[it->first];
        if (b.kind == Kind::Code && (action != 3 || b.codeStart == blocks()[index].codeStart)) {
            cacheCost -= it->second.cost;
            it = cache.erase(it);
        } else {
            maxWidth = std::max(maxWidth, it->second.width + left());
            ++it;
        }
    }
    if (action == 3)
        codeWidths.erase(blocks()[index].codeStart);
    else
        codeWidths.clear();
    codeButtons.clear();
    if (device())
        layout(at);
    scroll = heights.before(at) + std::min(within, std::max(0., (double)heights.values[at] - 1));
    if (prefs.wrapCode)
        horizontal = 0;
    bars();
    queueFindMarkers();
    invalidate();
}

void App::reuseLayouts(const Document &previous) {
    auto existing = std::move(cache);
    clearLayouts();
    auto &next = doc->blocks;
    // Reuse only bounded independent text layouts. Rich table tracks, image
    // resources, and code groups are measured in the new revision instead.
    auto reuse = [&](size_t oldIndex, Layout &entry, size_t i) {
        if (i >= next.size() || oldIndex >= previous.blocks.size() || cache.contains(i) || entry.plain ||
            !sameTextLayout(previous, previous.blocks[oldIndex], *doc, next[i]))
            return false;
        for (auto &part : entry.parts)
            part.start = next[i].start + (part.start - previous.blocks[oldIndex].start);
        cacheCost += entry.cost;
        maxWidth = std::max(maxWidth, entry.width + left());
        cache.emplace(i, std::move(entry));
        return true;
    };
    for (auto &[index, entry] : existing) {
        if (!reuse(index, entry, index) && previous.blocks.size() - index <= next.size())
            reuse(index, entry, next.size() - (previous.blocks.size() - index));
    }
}
void App::resetLayout(bool keep, const Document *previous, Heights *prepared) {
    queueFindMarkers();
    codeButtons.clear();
    pressedCode = pressedFold = copiedCode = SIZE_MAX;
    pressedTask = UINT32_MAX;
    KillTimer(hwnd, 19);
    hoverLink(L"");
    stopScrolling();
    auto prior = layoutDocument.lock();
    bool same = doc && prior == doc && geometry.source == source;
    bool sameSize = geometry == layoutSize();
    if (same && keep && sameSize && heights.values.size() == blocks().size()) {
        // Height-only resizes and moves inside the reading margins do not
        // change wrapping. Retain all measured content.
        maxWidth = 0;
        for (auto &[_, item] : cache)
            maxWidth = std::max(maxWidth, item.width + left());
        bars();
        invalidate();
        return;
    }
    KillTimer(hwnd, 26);
    if (reflow) {
        reflow->cancel = true;
        reflow.reset();
    }
    bool reusable = previous && prior && prior.get() == previous && doc && !source && sameSize &&
                    !doc->plainSource && !prior->plainSource && !informationView;
    size_t index = heights.find(scroll);
    double within =
        heights.values.empty()
            ? 0
            : std::clamp((scroll - heights.before(index)) / std::max(1.f, heights.values[index]), 0., 1.);
    double ratio = heights.total() > 0 ? scroll / heights.total() : 0;
    codeView.attach(doc);
    layoutDocument = doc;
    geometry = layoutSize();
    if (reusable)
        reuseLayouts(*prior);
    else
        clearLayouts();
    if (!doc) {
        heights.reset(0);
        scroll = horizontal = 0;
        invalidate();
        return;
    }
    auto &bs = blocks();
    bool defer = keep && !source && !doc->plainSource && bs.size() > 16384 && (same || reusable) &&
                 heights.values.size() == bs.size();
    if (prepared && prepared->values.size() == bs.size())
        heights = std::move(*prepared);
    else if (defer)
        SetTimer(hwnd, 26, 100, nullptr);
    else
        heights.build(bs.size(), [&](size_t i) { return estimate(bs[i]); });
    for (auto &[i, item] : cache)
        heights.set(i, item.height);
    if (keep && (same || reusable) && index < bs.size()) {
        if (device())
            layout(index);
        scroll = heights.before(index) + within * heights.values[index];
    } else
        scroll = keep ? ratio * heights.total() : 0;
    if (!keep || !sameSize)
        horizontal = 0;
    bars();
    invalidate();
}
void App::updateEstimates() {
    // Debounce large-document reflow. While a divider is moving, the visible
    // text is remeasured immediately and the old offscreen estimates suffice.
    if (!doc || source || layoutDocument.lock() != doc) {
        KillTimer(hwnd, 26);
        return;
    }
    if (!reflow) {
        auto work = std::make_shared<Reflow>();
        reflow = work;
        startJob(work, [work, current = doc, size = geometry, folded = codeView.folded] {
            auto &bs = current->blocks;
            work->index.build(
                bs.size(),
                [&](size_t i) -> double {
                    auto &b = bs[i];
                    if (b.kind == Kind::Code && folded.contains(b.codeStart))
                        return b.continuation ? 0 : 56 * size.zoom;
                    return size.estimate(b, current->text);
                },
                &work->cancel);
        });
        return;
    }
    if (!reflow->done.load(std::memory_order_acquire))
        return;
    auto work = std::move(reflow);
    KillTimer(hwnd, 26);
    if (work->cancel || !work->error.empty() || work->index.values.size() != blocks().size())
        return;
    auto i = heights.find(scroll);
    auto within = scroll - heights.before(i);
    heights = std::move(work->index);
    for (auto &[at, item] : cache)
        heights.set(at, item.height);
    auto next = heights.before(i) + within;
    if (scrollAnimating)
        scrollTarget += next - scroll;
    scroll = next;
    bars();
    queueFindMarkers();
    invalidate();
}
