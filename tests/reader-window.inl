// Included only in the instrumented build, after the window implementation.
#ifndef VMD_TESTING
#error "Window verification belongs only in vmd-test.exe"
#endif
static LRESULT CALLBACK searchCharProbe(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR,
                                        DWORD_PTR data) {
    if (msg == WM_CHAR)
        ++*(unsigned *)data;
    return DefSubclassProc(window, msg, wp, lp);
}
#include "test-keyboard.h"
void App::verifyUi() {
    TestKeyboard neutralKeys;
    ClipboardProbe clipboard;
    struct ProbeScope {
        explicit ProbeScope(ClipboardProbe &probe) {
            clipboardProbe = &probe;
        }
        ~ProbeScope() {
            clipboardProbe = nullptr;
        }
    } scope(clipboard);
    auto check = [&](bool ok, const char *name) {
        checksPassed &= ok;
        std::ofstream out(std::filesystem::path(verifyFile), std::ios::app);
        out << "{\"check\":\"" << name << "\",\"passed\":" << (ok ? "true" : "false") << "}\n";
    };
    switch (verifyStage++) {
    case 0:
        check(doc && !source && !loading, "formatted_default");
        for (size_t i = 0; i < blocks().size(); ++i) {
            auto &b = blocks()[i];
            if (b.kind == Kind::Table && doc->path.filename() == L"markdown-table-images.md") {
                unsigned expectedImages = 0;
                bool waiting = false;
                for (const auto &cell : b.cells)
                    if (cell.content)
                        visitBlocks(*cell.content, [&](const Block &child) {
                            if (child.image) {
                                ++expectedImages;
                                waiting |= !images->get(child.image->source(dark), doc->path.wstring());
                            }
                            return true;
                        });
                if (waiting) {
                    --verifyStage;
                    return;
                }
                auto &rendered = layout(i);
                unsigned bitmaps = 0;
                bool links = true;
                double savedScroll = scroll;
                scroll = heights.before(i);
                for (const auto &part : rendered.parts)
                    if (part.bitmap) {
                        ++bitmaps;
                        links &= linkAt(documentLeft() + part.x + part.width / 2,
                                        top + part.y + part.height / 2) == L"https://example.com/table";
                    }
                scroll = savedScroll;
                check(expectedImages == 1 && bitmaps == expectedImages,
                      "markdown_table_images_render_inside_their_rows");
                check(links, "markdown_table_image_links_hit_their_destinations");
            }
            if (b.kind == Kind::Heading && text().substr(b.start, b.length) == L"Statistics") {
                auto &heading = layout(i);
                bool adjacent = i + 1 < blocks().size() && blocks()[i + 1].image;
                check(adjacent, "statistics_badges_immediately_follow_heading");
                if (adjacent) {
                    auto &badges = layout(i + 1);
                    float firstY = badges.parts.empty() ? 0.f : badges.parts.front().y;
                    check(heading.parts.size() == 1 && firstY == 0.f &&
                              std::abs(heading.height - heading.parts.front().height - 14 * zoom) < .01f,
                          "statistics_badges_have_only_normal_heading_spacing");
                }
            }
            if (b.image && b.image->icons && doc->path.filename() == L"inline-images.md") {
                auto &child = b.image->icons->front();
                if (!images->get(child.image->source(dark), doc->path.wstring())) {
                    --verifyStage;
                    return;
                }
                auto rendered = nativeLayout(b, 600);
                bool found = rendered.parts.size() == 1 && rendered.parts[0].icons.size() == 1;
                if (found) {
                    auto &box = rendered.parts[0].icons.front().bounds;
                    found = box.left > 0 && std::abs(box.right - box.left - 72 * zoom) < .1f &&
                            std::abs(box.bottom - box.top - 20 * zoom) < .1f && box.top >= 0 &&
                            box.bottom <= rendered.parts[0].height;
                }
                check(found, "linked_inline_icon_occupies_its_text_range");
            }
            if (b.image && b.image->inlineImages && doc->path.filename() == L"inline-images.md") {
                for (auto &child : *b.image->inlineImages)
                    if (!images->get(child.image->source(dark), doc->path.wstring())) {
                        --verifyStage;
                        return;
                    }
                auto wide = nativeLayout(b, 1200);
                auto narrow = nativeLayout(b, 240);
                check(wide.parts.size() == 7 &&
                          std::all_of(wide.parts.begin(), wide.parts.end(),
                                      [](const Part &p) { return p.bitmap && p.y == 0; }),
                      "linked_badges_share_one_row_when_they_fit");
                check(narrow.parts.size() == 7 && narrow.parts.back().y > 0 &&
                          std::all_of(
                              narrow.parts.begin(), narrow.parts.end(),
                              [](const Part &p) { return p.bitmap && p.x >= 0 && p.x + p.width <= 240; }),
                      "linked_badges_wrap_within_available_width");
                auto &rendered = layout(i);
                double savedScroll = scroll;
                scroll = heights.before(i);
                bool links = rendered.parts.size() == b.image->inlineImages->size();
                for (size_t badge = 0; links && badge < rendered.parts.size(); ++badge) {
                    auto &part = rendered.parts[badge];
                    auto &child = (*b.image->inlineImages)[badge];
                    links &= !child.runs.empty() &&
                             linkAt(documentLeft() + part.x + part.width / 2,
                                    top + part.y + part.height / 2) == child.runs.front().link;
                }
                check(links, "each_inline_badge_hits_its_own_link");
                scroll = savedScroll;
                float savedZoom = zoom, savedDpi = dpi;
                bool sharp = true, waiting = false;
                for (float testDpi : {96.f, 120.f, 144.f, 192.f}) {
                    for (float factor : {.75f, 1.f, 1.5f, 2.f}) {
                        dpi = testDpi;
                        zoom = factor;
                        auto badge = nativeLayout(b.image->inlineImages->front(), 1200);
                        waiting |= badge.imagePending;
                        if (badge.bitmap) {
                            auto pixels = badge.bitmap->GetPixelSize();
                            sharp &= pixels.width >= (badge.width - badge.left) * dpi / 96.f &&
                                     pixels.height >= (badge.height - 18 * zoom) * dpi / 96.f;
                        } else
                            sharp = false;
                    }
                }
                zoom = savedZoom;
                dpi = savedDpi;
                if (waiting) {
                    --verifyStage;
                    return;
                }
                check(sharp, "svg_badge_bitmap_covers_dpi_and_zoom_without_changing_layout_size");
            }
            if (b.image && (!b.image->lightUrl.empty() || !b.image->darkUrl.empty())) {
                auto image = images->get(b.image->source(dark), doc->path.wstring());
                if (!image) {
                    --verifyStage;
                    return;
                }
                auto &l = layout(i);
                check(image->ready && l.bitmap, "picture_selected_source_decodes_and_renders");
            }
            if (b.kind != Kind::Image || !b.image || !b.image->width || !b.image->height)
                continue;
            auto image = images->get(b.image->source(dark), doc->path.wstring());
            if (!image) {
                --verifyStage;
                return;
            }
            float savedZoom = zoom;
            for (float factor : {.5f, 1.f, 2.f}) {
                zoom = factor;
                clearLayouts();
                auto &l = layout(i);
                auto bounds = blockBounds(i, l, 0);
                float fit = std::min(1.f, std::max(80.f, contentWidth() - l.left) / (b.image->width * zoom));
                check(l.bitmap && std::abs(bounds.right - bounds.left - b.image->width * zoom * fit) < .01f &&
                          std::abs(bounds.bottom - bounds.top - b.image->height * zoom * fit) < .01f,
                      "html_image_bitmap_bounds_respect_dimensions_and_zoom");
            }
            zoom = savedZoom;
            resetLayout(false);
        }
        {
            float right = 0;
            clearLayouts();
            for (size_t i = 0; i < std::min<size_t>(64, blocks().size()); ++i)
                right = std::max(right, left() + layout(i).width);
            bars();
            check(right > width || maxWidth <= width, "fitting_document_does_not_scroll_empty_right_margin");
        }
        {
            auto popup = createMenu();
            check(GetMenuItemCount(popup) == 20, "file_operations_menu_items");
            auto automatic = std::find_if(menuRows.begin(), menuRows.end(),
                                          [](const MenuRow &row) { return row.id == 126; });
            check(automatic != menuRows.end() && automatic->text == L"Automatic updates" &&
                      !automatic->checked,
                  "automatic_updates_default_unchecked");
            bool rowsValid = true;
            for (auto &row : menuRows) {
                MEASUREITEMSTRUCT measure{};
                measure.itemData = (ULONG_PTR)&row;
                measureMenu(measure);
                rowsValid &= measure.itemHeight > 0;
                if (row.id >= 130 && row.id <= 134)
                    rowsValid &= row.enabled;
            }
            check(rowsValid, "menu_dpi_measurements_and_enabled_file_actions");
            DestroyMenu(popup);
            command(126);
            popup = createMenu();
            automatic = std::find_if(menuRows.begin(), menuRows.end(),
                                     [](const MenuRow &row) { return row.id == 126; });
            check(prefs.automaticUpdates && automatic != menuRows.end() && automatic->checked,
                  "automatic_updates_menu_toggles_on");
            DestroyMenu(popup);
            command(126);
            check(!prefs.automaticUpdates && !updateTimerStarted,
                  "automatic_updates_unticking_cancels_schedule");
            auto current = doc;
            doc.reset();
            popup = createMenu();
            bool disabled = true;
            for (auto &row : menuRows)
                if (row.id >= 130 && row.id <= 134)
                    disabled &= !row.enabled;
            check(disabled, "file_actions_disabled_without_document");
            DestroyMenu(popup);
            ValidateRect(canvas, nullptr);
            message(WM_SIZE, SIZE_RESTORED, 0);
            check(GetUpdateRect(canvas, nullptr, FALSE) != FALSE,
                  "empty_view_resize_requests_document_repaint");
            doc = std::move(current);
            resetLayout();
        }
        for (size_t i = 0; i < blocks().size(); ++i) {
            auto &row = blocks()[i];
            if (row.kind != Kind::Table || std::none_of(row.cells.begin(), row.cells.end(),
                                                        [](const Cell &cell) { return !!cell.content; }))
                continue;
            size_t readyImages = 0;
            bool pending = false;
            std::function<void(const Block &)> inspect = [&](const Block &child) {
                if (child.image) {
                    auto image = images->get(child.image->source(dark), doc->path.wstring());
                    pending |= !image;
                    readyImages += image && image->ready ? 1 : 0;
                }
                for (auto &cell : child.cells)
                    if (cell.content)
                        for (auto &nested : *cell.content)
                            inspect(nested);
            };
            inspect(row);
            if (pending) {
                --verifyStage;
                return;
            }
            auto &rendered = layout(i);
            auto bitmaps = std::count_if(rendered.parts.begin(), rendered.parts.end(),
                                         [](const Part &part) { return !!part.bitmap; });
            check((size_t)bitmaps == readyImages, "html_cell_images_render_inside_their_table");
            check(rendered.cellEdges.size() == row.cells.size(), "html_table_keeps_cell_boundaries");
            bool contained = true;
            for (auto &part : rendered.parts)
                contained &= part.x >= rendered.left - .1f && part.x + part.width <= rendered.width + .1f &&
                             part.y >= 0 && part.y + part.height <= rendered.height + .1f;
            check(contained, "html_nested_content_stays_inside_table_bounds");
            if (row.table && row.cells.size() <= 256) {
                bool validGeometry = rendered.tableBorders.size() >= row.cells.size() + 1;
                auto first = rendered.tableBorders.size() - row.cells.size() - 1;
                for (size_t a = 0; validGeometry && a < row.cells.size(); ++a) {
                    auto rect = rendered.tableBorders[first + a];
                    validGeometry &= rect.left >= rendered.left - .1f && rect.right <= rendered.width + .1f &&
                                     rect.top >= 0 && rect.bottom <= rendered.height + .1f;
                    for (size_t b = a + 1; b < row.cells.size(); ++b) {
                        auto other = rendered.tableBorders[first + b];
                        if (row.cells[a].row == row.cells[b].row)
                            validGeometry &= std::abs(rect.top - other.top) < .1f;
                        if (row.cells[a].column == row.cells[b].column)
                            validGeometry &= std::abs(rect.left - other.left) < .1f;
                        if (!row.table->overlap)
                            validGeometry &=
                                std::min(rect.right, other.right) - std::max(rect.left, other.left) < .1f ||
                                std::min(rect.bottom, other.bottom) - std::max(rect.top, other.top) < .1f;
                    }
                }
                check(validGeometry, "html_spans_share_grid_boundaries_without_internal_cell_overlap");
                if (validGeometry) {
                    float footerTop = 1e20f, bodyBottom = 0;
                    for (size_t a = 0; a < row.cells.size(); ++a) {
                        auto &cell = row.cells[a];
                        auto group = std::find_if(
                            row.table->groups.begin(), row.table->groups.end(), [&](const TableRowGroup &g) {
                                return cell.row >= g.first && cell.row < g.first + g.rows;
                            });
                        auto rect = rendered.tableBorders[first + a];
                        if (group != row.table->groups.end() && group->section == TableSection::Foot)
                            footerTop = std::min(footerTop, rect.top);
                        else
                            bodyBottom = std::max(bodyBottom, rect.bottom);
                    }
                    if (footerTop < 1e20f)
                        check(footerTop >= bodyBottom - .1f, "html_footer_renders_below_body");
                }
            }
        }
        check(fullscreen, "fullscreen_default");
        if (fullscreen)
            toggleFullscreen();
        check(!(GetWindowLongW(hwnd, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL)),
              "no_native_scrollbar_resize_cycle");
        check(IsWindowVisible(buttons[0]) != FALSE, "toolbar_visible");
        {
            RECT originalBounds;
            GetWindowRect(hwnd, &originalBounds);
            auto originalDpi = dpi;
            auto originalDocument = doc;
            auto originalTheme = dark;
            auto originalAnchor = anchor, originalCaret = caret;
            anchor = 1;
            caret = 3;
            for (bool full : {false, true}) {
                if (fullscreen != full)
                    toggleFullscreen();
                for (UINT testDpi : {96u, 120u, 144u, 192u, 216u, 288u, 96u}) {
                    LONG x = testDpi == 144 ? -1280 : 80;
                    RECT suggested{x, 80, x + 1200, 900};
                    auto previousUpdates = viewportUpdates;
                    SendMessageW(hwnd, WM_DPICHANGED, MAKELONG(testDpi, testDpi), (LPARAM)&suggested);
                    RECT client, control, zoomBounds;
                    GetClientRect(hwnd, &client);
                    GetWindowRect(buttons[0], &control);
                    GetWindowRect(zoomPanel, &zoomBounds);
                    POINT zoomPoint{zoomBounds.right, zoomBounds.bottom};
                    ScreenToClient(hwnd, &zoomPoint);
                    float targetX = 0, targetY = 0;
                    if (target)
                        target->GetDpi(&targetX, &targetY);
                    check(dpi == testDpi && viewportUpdates > previousUpdates &&
                              std::abs(width - (client.right / scale() - 12)) < .01f &&
                              control.right - control.left == (int)(34 * scale()) &&
                              zoomPoint.x < client.right && zoomPoint.y < client.bottom &&
                              (!target || (targetX == testDpi && targetY == testDpi)),
                          full ? "simulated_fullscreen_dpi_geometry" : "simulated_windowed_dpi_geometry");
                    check(doc == originalDocument && anchor == 1 && caret == 3 && dark == originalTheme,
                          "simulated_dpi_preserves_document_selection_and_theme");
                    RECT searchBounds;
                    GetWindowRect(search, &searchBounds);
                    MapWindowPoints(nullptr, hwnd, (POINT *)&searchBounds, 2);
                    check(!IsWindowVisible(search) ||
                              (searchBounds.left >= 28 * scale() &&
                               searchBounds.right <= (28 + searchBoxWidth() - searchCountWidth()) * scale() &&
                               searchBounds.top >= searchY() * scale() &&
                               searchBounds.bottom <= (searchY() + 34) * scale()),
                          "search_edit_right_edge_stays_inside_rounded_field_at_each_dpi");
                    double sum = 0;
                    bool indexValid = true;
                    for (size_t i = 0; i < heights.values.size(); ++i) {
                        indexValid &= std::abs(heights.before(i) - sum) < .001;
                        sum += heights.values[i];
                    }
                    check(indexValid && std::abs(heights.total() - sum) < .001,
                          "linear_height_index_matches_prefix_sums_after_dpi_change");
                }
            }
            if (fullscreen)
                toggleFullscreen();
            SendMessageW(hwnd, WM_DPICHANGED, MAKELONG((UINT)originalDpi, (UINT)originalDpi),
                         (LPARAM)&originalBounds);
            anchor = originalAnchor;
            caret = originalCaret;
        }

        command(102);
        break;
    case 1:
        check(source && text() == doc->source(), "exact_readonly_source");
        SendMessageW(hwnd, WM_CHAR, 'X', 0);
        check(text() == doc->source(), "typing_does_not_edit");
        command(102);
        command(103);
        break;
    case 2:
        check(!source && dark == (prefs.theme == 1), "view_and_theme_toggle");
        for (size_t i = 0; i < blocks().size(); ++i) {
            auto &b = blocks()[i];
            if (b.image && (!b.image->lightUrl.empty() || !b.image->darkUrl.empty())) {
                auto image = images->get(b.image->source(dark), doc->path.wstring());
                if (!image) {
                    --verifyStage;
                    return;
                }
                check(image->ready && layout(i).bitmap, "picture_renders_after_theme_switch");
            }
        }
        check((COLORREF)SendMessageW(tooltip, TTM_GETTIPBKCOLOR, 0, 0) ==
                      (dark ? RGB(28, 34, 45) : RGB(255, 255, 255)) &&
                  (COLORREF)SendMessageW(tooltip, TTM_GETTIPTEXTCOLOR, 0, 0) ==
                      (dark ? RGB(229, 233, 240) : RGB(32, 41, 56)) &&
                  (HFONT)SendMessageW(tooltip, WM_GETFONT, 0, 0) == uiFont,
              "tooltip_uses_current_theme_and_dpi_font");
        {
            auto original = doc;
            bool originalTheme = dark;
            doc = std::make_shared<Document>(
                parse(L"[Example link](https://example.com/path) plain <u>underlined</u>\n"));
            for (bool theme : {false, true}) {
                dark = theme;
                resetLayout(false);
                scroll = 0;
                horizontal = 0;
                auto &part = layout(0).parts.front();
                BOOL underlined = TRUE, explicitUnderline = FALSE;
                part.layout->GetUnderline(0, &underlined);
                part.layout->GetUnderline((UINT32)doc->text.find(L"underlined"), &explicitUnderline);
                check(!underlined && explicitUnderline,
                      theme ? "dark_links_have_no_underline_and_preserve_explicit_underline"
                            : "light_links_have_no_underline_and_preserve_explicit_underline");
                FLOAT x = 0, y = 0;
                DWRITE_HIT_TEST_METRICS metrics{};
                part.layout->HitTestTextPosition(0, FALSE, &x, &y, &metrics);
                x += documentLeft() + part.x + metrics.width / 2;
                y += top + part.y + metrics.height / 2;
                check(linkAt(x, y) == L"https://example.com/path" &&
                          documentCursor(x, y) == LoadCursorW(nullptr, IDC_HAND) &&
                          linkAt(width - 2, y).empty(),
                      theme ? "dark_link_hover_hits_glyphs_only" : "light_link_hover_hits_glyphs_only");
                hoverLink(linkAt(x, y));
                check(hoveredLink == L"https://example.com/path", "link_hover_shows_destination");
                invalidate();
                UpdateWindow(canvas);
                canvasProc(canvas, WM_MOUSELEAVE, 0, 0);
                check(hoveredLink.empty(), "link_destination_clears_on_mouse_leave");
                // Exercise the native popup through the canvas, without opening any destination.
                KillTimer(hwnd, 10);
                auto savedAnchor = anchor, savedCaret = caret;
                POINT point{(LONG)((x + canvasLeft) * scale()), (LONG)(y * scale())};
                ClientToScreen(hwnd, &point);
                for (const auto &destination :
                     {L"https://example.com/path", L"src/document.h", L"#heading", L"docs/\u00e5 file.md"}) {
                    doc->blocks.front().runs.front().link = destination;
                    SetTimer(hwnd, 20, 30, [](HWND window, UINT, UINT_PTR timer, DWORD) {
                        KillTimer(window, timer);
                        PostMessageW(window, WM_KEYDOWN, VK_DOWN, 0);
                        PostMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
                    });
                    SetTimer(hwnd, 21, 2000, [](HWND window, UINT, UINT_PTR timer, DWORD) {
                        KillTimer(window, timer);
                        EndMenu();
                    });
                    canvasProc(canvas, WM_CONTEXTMENU, (WPARAM)canvas, MAKELPARAM(point.x, point.y));
                    KillTimer(hwnd, 20);
                    KillTimer(hwnd, 21);
                    auto &copied = clipboard.content;
                    check(copied == destination && notice == L"Link copied." && anchor == savedAnchor &&
                              caret == savedCaret && scroll == 0,
                          theme ? "dark_context_menu_copies_exact_link_without_navigation"
                                : "light_context_menu_copies_exact_link_without_navigation");
                }
                doc->blocks.front().runs.front().link = L"https://example.com/path";
                notice.clear();
                SetTimer(hwnd, 10, 120, nullptr);
                source = true;
                check(linkAt(x, y).empty(), "source_view_does_not_preview_links");
                source = false;
            }
            {
                auto savedAnchor = anchor, savedCaret = caret;
                auto savedRawBlocks = std::move(rawBlocks);
                auto rightClick = [&](float x, float y) {
                    POINT point{(LONG)((x + canvasLeft) * scale()), (LONG)(y * scale())};
                    ClientToScreen(hwnd, &point);
                    canvasProc(canvas, WM_CONTEXTMENU, (WPARAM)canvas, MAKELPARAM(point.x, point.y));
                };
                std::wstring input = L"[\u00e5 link](https://example.com) ";
                for (int i = 0; i < 150; ++i)
                    input += L"wrapped text ";
                input += L"\n\nSecond paragraph.\n";
                doc = std::make_shared<Document>(parse(input));
                rawBlocks = sourceBlocks(doc->source());
                for (bool raw : {false, true}) {
                    source = raw;
                    resetLayout(false);
                    scroll = 6;
                    horizontal = 0;
                    anchor = (uint32_t)text().size();
                    caret = 0;
                    auto expected = text();
                    auto &part = layout(0).parts.front();
                    FLOAT x = 0, y = 0;
                    DWRITE_HIT_TEST_METRICS metrics{};
                    part.layout->HitTestTextPosition(0, FALSE, &x, &y, &metrics);
                    x += documentLeft() + part.x + metrics.width / 2;
                    y += top + part.y + metrics.height / 2 - (float)scroll;

                    BYTE keys[256]{};
                    GetKeyboardState(keys);
                    auto control = keys[VK_CONTROL];
                    keys[VK_CONTROL] = 0x80;
                    SetKeyboardState(keys);
                    SendMessageW(hwnd, WM_KEYDOWN, 'C', 0);
                    keys[VK_CONTROL] = control;
                    SetKeyboardState(keys);
                    check(clipboard.content == expected && notice == copiedSelectionNotice,
                          raw ? "source_ctrl_c_copies_selection" : "reader_ctrl_c_copies_selection");

                    check(copyText(hwnd, L"sentinel"), "selection_copy_sets_clipboard_sentinel");
                    rightClick(2, y);
                    check(clipboard.content == L"sentinel", "selection_right_click_ignores_margin");
                    auto firstDeadline = GetTickCount64() + 1;
                    copiedSelectionUntil = firstDeadline;
                    rightClick(x, y);
                    SendMessageW(hwnd, WM_TIMER, 24, 0);
                    check(clipboard.content == expected && notice == copiedSelectionNotice &&
                              anchor == expected.size() && caret == 0 && copiedSelectionUntil > firstDeadline,
                          raw ? "source_right_click_copies_selection"
                              : "reader_right_click_copies_selected_link_text");

                    copiedSelectionUntil = 0;
                    SendMessageW(hwnd, WM_TIMER, 24, 0);
                    check(notice.empty(), "selection_copy_notice_expires");

                    clipboard.unavailable = true;
                    rightClick(x, y);
                    clipboard.unavailable = false;
                    check(notice == L"The clipboard is unavailable. Try again." &&
                              clipboard.content == expected,
                          "selection_copy_reports_clipboard_failure");
                    notice.clear();
                }
                source = false;
                rawBlocks = std::move(savedRawBlocks);
                anchor = savedAnchor;
                caret = savedCaret;
            }
            dark = originalTheme;
            doc = original;
            resetLayout(false);
        }
        {
            auto original = doc;
            const double originalScroll = 10;
            doc = std::make_shared<Document>(parse(L"<table><tr><td>Before<hr>After</td></tr></table>\n"));
            resetLayout(false);
            auto &ruledCell = layout(0);
            check(std::count_if(ruledCell.parts.begin(), ruledCell.parts.end(),
                                [](const Part &p) { return !p.layout && !p.bitmap && p.width > 0; }) == 1,
                  "rich_cell_retains_horizontal_rule_geometry");
            std::wstring mappedSource;
            for (unsigned line = 0; line < 300; ++line)
                mappedSource += L"Paragraph.\n\n";
            mappedSource += std::wstring(6000, L'x');
            doc = std::make_shared<Document>(parse(mappedSource, nullptr, 0xffffffff, true));
            resetLayout(false);
            auto lastBlock = doc->blocks.size() - 1;
            layout(lastBlock);
            scroll = heights.before(lastBlock) + heights.values[lastBlock] / 2;
            double mappedPosition = previewSourcePosition();
            auto snapshot = doc->sourceBuffer;
            std::wstring onDisk;
            for (wchar_t c : mappedSource) {
                if (c == L'\n')
                    onDisk += L'\r';
                onDisk += c;
            }
            doc->sourceBuffer = std::make_shared<const std::wstring>(std::move(onDisk));
            check(*snapshot == mappedSource && previewSourcePosition() == mappedPosition &&
                      doc->sourceMapLength == mappedSource.size(),
                  "saved_crlf_source_preserves_editor_coordinate_mapping");
            auto linePosition = doc->blocks[lastBlock].start + 64;
            showText(linePosition, false);
            check(!textBounds(linePosition, linePosition + 1).empty(),
                  "accessible_bottom_alignment_reveals_line_inside_tall_paragraph");
            rawBlocks.clear();
            scroll = heights.total();
            bars();
            toggleSource();
            check(source && std::abs(scroll + height - top - bottom - heights.total()) < 1,
                  "source_switch_at_document_end_keeps_last_line");
            toggleSource();
            check(!source && std::abs(scroll + height - top - bottom - heights.total()) < 1,
                  "return_from_source_at_document_end_keeps_last_line");
            rawBlocks.clear();
            doc = std::make_shared<Document>(parse(L"Normal <sub>Windows host pairing screen</sub> after\n"));
            resetLayout(false);
            auto &caption = layout(0).parts.front();
            float normalSize = 0, captionSize = 0, afterSize = 0;
            caption.layout->GetFontSize(0, &normalSize);
            caption.layout->GetFontSize(7, &captionSize);
            caption.layout->GetFontSize((UINT32)doc->text.find(L"after"), &afterSize);
            check(std::abs(captionSize - normalSize * .75f) < .01f && afterSize == normalSize,
                  "sub_caption_is_smaller_and_restores_following_text_size");
            doc = original;
            clearLayouts();
            auto &readableBlock = plainLayout(0);
            uint32_t readableCharacters = 0;
            for (auto &part : readableBlock.parts)
                readableCharacters += part.length;
            check(readableBlock.plain && !source && readableCharacters == doc->blocks.front().length,
                  "local_plain_fallback_preserves_formatted_view_and_block_text");
            auto tableFallback = std::make_shared<Document>();
            tableFallback->text = L"first omitted second";
            Block tableBlock;
            tableBlock.kind = Kind::Table;
            tableBlock.length = (uint32_t)tableFallback->text.size();
            tableBlock.cells.push_back({0, 5});
            tableBlock.cells.push_back({14, 6});
            tableFallback->blocks.push_back(std::move(tableBlock));
            doc = tableFallback;
            resetLayout(false);
            auto &readableTable = plainLayout(0);
            check(readableTable.parts.size() == 2 && readableTable.parts[0].start == 0 &&
                      readableTable.parts[0].length == 5 && readableTable.parts[1].start == 14 &&
                      readableTable.parts[1].length == 6,
                  "table_fallback_preserves_disjoint_cell_ranges");
            auto emergency = std::make_shared<Document>();
            emergency->sourceBuffer =
                std::make_shared<const std::wstring>(L"# Original title\n\nComplete readable content.");
            emergency->plainSource = true;
            emergency->blocks = sourceBlocks(emergency->source());
            for (auto &block : emergency->blocks)
                block.kind = Kind::Paragraph;
            doc = emergency;
            resetLayout(false);
            check(!source && text() == emergency->source() && !layout(0).parts.empty(),
                  "parser_fallback_stays_in_reading_view_with_complete_text");
            doc = original;
            resetLayout(false);
            {
                float savedWidth = width, savedZoom = zoom;
                width = 900;
                zoom = 1;
                doc = std::make_shared<Document>(
                    parse(L"Full installer: `VolturaAir-Setup-<version>-win-x64-full.exe` includes "
                          L"runtimes.\n"));
                resetLayout(false);
                auto &inlinePart = layout(0).parts.front();
                check(inlinePart.inlineCode.size() == 1 && inlinePart.keycaps.empty(),
                      "single_backtick_code_has_one_background_inside_prose");
                auto originalText = doc->text;
                rawBlocks = sourceBlocks(doc->source());
                source = true;
                resetLayout(false);
                check(layout(0).parts.front().inlineCode.empty(),
                      "source_view_has_no_inline_code_background");
                source = false;
                rawBlocks.clear();
                width = 320;
                zoom = 1.5f;
                resetLayout(false);
                auto &wrappedInline = layout(0).parts.front();
                bool bounded = wrappedInline.inlineCode.size() > 1;
                for (auto rect : wrappedInline.inlineCode)
                    bounded &= rect.left >= -.01f && rect.right <= wrappedInline.width + .1f &&
                               rect.top >= 0 && rect.bottom <= wrappedInline.height + .1f;
                check(bounded && doc->text == originalText,
                      "inline_code_background_wraps_at_zoom_without_changing_text");
                width = 900;
                zoom = 1;
                doc = std::make_shared<Document>(parse(L"```typescript\nconst value = 42; // sample\n```\n"));
                resetLayout(false);
                check(layout(0).parts.front().inlineCode.empty(),
                      "fenced_code_keeps_its_existing_block_background");
                resetLayout(false);
                invalidate();
                UpdateWindow(canvas);
                check(codeButtons.size() == 1 && !layout(0).parts.front().codeTokens.empty(),
                      "code_copy_button_and_syntax_tokens_render");
                if (!codeButtons.empty()) {
                    auto r = codeButtons.front().bounds;
                    float x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
                    check(documentCursor(x, y) == LoadCursorW(nullptr, IDC_HAND), "code_copy_hand_cursor");
                    auto point = MAKELPARAM((int)((x + canvasLeft) * scale()), (int)(y * scale()));
                    message(WM_MOUSEMOVE, 0, point);
                    message(WM_LBUTTONDOWN, 0, point);
                    message(WM_LBUTTONUP, 0, point);
                    bool exact = clipboard.content == codeText(0);
                    check(exact && copiedCode == 0 && !dragging,
                          "code_button_copies_exact_text_and_confirms");
                    source = true;
                    check(codeButtonAt(x, y) == SIZE_MAX, "source_view_has_no_code_copy_hit_target");
                    source = false;
                    canvasProc(canvas, WM_MOUSELEAVE, 0, 0);
                    check(codePointerX == -1, "code_copy_tooltip_clears_on_leave");
                }
                {
                    auto textBefore = std::wstring(codeText(0));
                    changeCodeDisplay(5, 0);
                    check(layout(0).lineNumbers && codeText(0) == textBefore,
                          "code_gutter_preserves_copy_text");
                    changeCodeDisplay(4, 0);
                    check(layout(0).parts.front().layout->GetWordWrapping() == DWRITE_WORD_WRAPPING_WRAP,
                          "code_wrap_switch");
                    changeCodeDisplay(3, 0);
                    check(layout(0).parts.empty() && codeText(0) == textBefore,
                          "collapsed_code_preserves_copy_text");
                    jump(blocks()[0].start, true);
                    check(!codeView.collapsed(blocks()[0]) && !layout(0).parts.empty(),
                          "jump_opens_folded_code");
                    changeCodeDisplay(4, 0);
                    changeCodeDisplay(5, 0);
                }
                width = 1700;
                zoom = 1;
                doc = std::make_shared<Document>(parse(L"```\n" + std::wstring(114, L'x') + L"\n```\n"));
                resetLayout(false);
                float right = left() + layout(0).width;
                bars();
                check(right > width - left() && right < width && maxWidth <= width,
                      "code_fitting_in_centering_margin_needs_no_horizontal_scrollbar");
                for (float factor : {1.f, 2.f, 3.f}) {
                    width = 900;
                    zoom = factor;
                    resetLayout(false);
                    auto &code = layout(0);
                    DWRITE_TEXT_METRICS metrics{};
                    code.parts.front().layout->GetMetrics(&metrics);
                    float textRight = code.parts.front().x + metrics.widthIncludingTrailingWhitespace;
                    check(code.width >= contentWidth() && code.width >= textRight + 14 * zoom,
                          "code_background_contains_unwrapped_text_and_zoomed_padding");
                    horizontal = maxWidth;
                    bars();
                    check(documentLeft() + code.width <= width + .01f,
                          "code_right_padding_is_reachable_by_horizontal_scrolling");
                }
                width = savedWidth;
                zoom = savedZoom;
                doc = original;
                resetLayout(false);
            }
            {
                float savedZoom = zoom;
                for (float factor : {.5f, 1.f, 2.f, 3.f}) {
                    zoom = factor;
                    doc = std::make_shared<Document>(
                        parse(L"> | A | B |\n> | --- | --- |\n> | first | second |\n\n"
                              L"> ![Missing image](missing-layout-test.png)\n"));
                    resetLayout(false);
                    auto &table = layout(0);
                    auto tableBounds = blockBounds(0, table, 0);
                    check(std::abs(tableBounds.left - (documentLeft() + table.parts[0].x - 10 * zoom)) < .01f,
                          "nested_table_background_aligns_with_column_borders");
                    size_t imageIndex = 0;
                    while (imageIndex < blocks().size() && blocks()[imageIndex].kind != Kind::Image)
                        ++imageIndex;
                    check(imageIndex < blocks().size(), "quoted_image_fixture_contains_image");
                    if (imageIndex == blocks().size())
                        throw std::runtime_error("Image fixture missing");
                    auto &image = layout(imageIndex);
                    auto imageBounds = blockBounds(imageIndex, image, 0);
                    check(std::abs(imageBounds.left - documentLeft() - 18 * zoom) < .01f,
                          "quoted_image_respects_text_indentation");
                    auto labelBounds = imageLabelBounds(imageBounds);
                    check(std::abs(labelBounds.left - imageBounds.left - 14 * zoom) < .01f &&
                              std::abs(labelBounds.top - imageBounds.top - 12 * zoom) < .01f,
                          "image_placeholder_label_scales_with_document_zoom");
                    auto narrowLabel = imageLabelBounds(D2D1::RectF(0, 0, 80, 48 * zoom));
                    check(narrowLabel.right > narrowLabel.left,
                          "narrow_image_placeholder_retains_positive_label_width");
                    std::wstring code = L"```\n";
                    for (int line = 0; line < 130; ++line)
                        code += std::wstring(63, L'x') + L"\n";
                    code += std::wstring(120, L'y') + L"\n```\n";
                    doc = std::make_shared<Document>(parse(std::move(code)));
                    resetLayout(false);
                    for (size_t n = 0; n < blocks().size(); ++n)
                        layout(n);
                    auto first = blockBounds(0, layout(0), 0);
                    auto second = blockBounds(1, layout(1), layout(0).height);
                    check(std::abs(first.right - second.right) < .01f,
                          "segmented_code_background_has_consistent_right_edge");
                    check(std::abs(first.bottom - second.top) < .01f,
                          "segmented_code_background_has_no_internal_gap");
                    check(codeText(0) == std::wstring_view(doc->text).substr(
                                             0, doc->blocks.back().start + doc->blocks.back().length),
                          "code_copy_includes_all_segmented_parts");
                }
                zoom = savedZoom;
                doc = original;
                resetLayout(false);
            }
            std::wstring wideTable = L"|";
            for (int column = 0; column < 16; ++column)
                wideTable += L" column " + std::to_wstring(column) + L" |";
            wideTable += L"\n|";
            for (int column = 0; column < 16; ++column)
                wideTable += L" --- |";
            wideTable += L"\n";
            doc = std::make_shared<Document>(parse(std::move(wideTable)));
            resetLayout(false);
            jump(doc->blocks.front().cells.back().start);
            check(horizontal > 0, "search_reveals_match_in_horizontally_scrolled_table");
            auto arrow = LoadCursorW(nullptr, IDC_ARROW), ibeam = LoadCursorW(nullptr, IDC_IBEAM);
            check(scrollbarAt(30, height + 6) == 2 && documentCursor(30, height + 6) == arrow,
                  "horizontal_scrollbar_uses_arrow_cursor");
            check(documentCursor(30, top + 20) == ibeam, "document_text_keeps_selection_cursor");
            scrollDrag = 2;
            check(documentCursor(30, top + 20) == arrow, "scrollbar_drag_keeps_arrow_outside_track");
            scrollDrag = 0;
            horizontal = 0;
            auto savedCaret = caret;
            key(VK_RIGHT);
            check(horizontal > 0 && caret == savedCaret, "right_arrow_scrolls_wide_content");
            key(VK_LEFT);
            check(horizontal == 0, "left_arrow_scrolls_back_and_clamps_at_start");
            for (int n = 0; n < 100; ++n)
                key(VK_RIGHT);
            check(horizontal <= std::max(0.f, maxWidth - width), "horizontal_arrow_scrolling_clamps_at_end");
            doc = std::make_shared<Document>(
                parse(L"Paragraph before the table.\n\n| A | B |\n| --- | --- |\n| first | second |\n"));
            resetLayout(false);
            layout(0);
            layout(1);
            maxWidth = width + 100;
            float originalLeft = documentLeft();
            key(VK_RIGHT);
            check(std::abs(documentLeft() - (originalLeft - horizontal)) < .001f,
                  "paragraphs_and_tables_share_horizontal_document_origin");
            const auto &paragraphPart = layout(0).parts.front();
            FLOAT hitX, hitY;
            DWRITE_HIT_TEST_METRICS hitMetrics{};
            paragraphPart.layout->HitTestTextPosition(8, FALSE, &hitX, &hitY, &hitMetrics);
            check(hit(documentLeft() + paragraphPart.x + hitX + hitMetrics.width * .25f,
                      top + paragraphPart.y + hitY + hitMetrics.height * .5f) == paragraphPart.start + 8,
                  "paragraph_selection_tracks_horizontal_scroll");
            jump(paragraphPart.start);
            check(horizontal == 0, "search_reveals_paragraph_after_horizontal_scroll");
            doc = std::make_shared<Document>(
                parse(L"| A | B |\n| --- | --- |\n| first | second |\n| last | row |\n"));
            resetLayout(false);
            check(layout(0).tableGap == 0 && layout(1).tableGap == 0 && layout(2).tableGap == 14 * zoom,
                  "table_rows_join_continuously_with_only_a_final_margin");
            doc = original;
            resetLayout(false);
            scroll = originalScroll;
            showAbout();
            check(informationView && !source && doc->path.empty() &&
                      doc->text.find(L"Open-source software") != std::wstring::npos,
                  "about_is_formatted_themed_document");
            check(heights.total() > height - top - bottom && IsWindowVisible(backButton),
                  "about_has_scrollbar_and_back_control");
            key(VK_ESCAPE);
            check(!informationView && doc == original &&
                      std::abs(scroll - std::clamp(originalScroll, 0.,
                                                   std::max(0., heights.total() - (height - top - bottom)))) <
                          1,
                  "about_escape_restores_document_and_position");
            key(VK_F1);
            check(informationView && !source && doc->path.empty() &&
                      doc->text.find(L"Using Voltura Markdown") != std::wstring::npos &&
                      doc->text.find(L"Find, copy and zoom") != std::wstring::npos &&
                      IsWindowVisible(backButton),
                  "f1_opens_formatted_help_with_back_control");
            bool keycapGeometry = false;
            for (size_t i = 0; i < blocks().size() && !keycapGeometry; ++i)
                for (auto &part : layout(i).parts)
                    keycapGeometry |= !part.keycaps.empty();
            check(keycapGeometry && doc->text.find(L"<kbd>") == std::wstring::npos,
                  "help_keyboard_shortcuts_have_cached_keycap_geometry");
            check(doc->text.find(L"Zoom in: press +") != std::wstring::npos &&
                      doc->text.find(L"Zoom out: press -") != std::wstring::npos,
                  "help_documents_plain_plus_and_minus_shortcuts");
            zoomBy(1);
            SendMessageW(hwnd, WM_CHAR, L'+', 1);
            check(std::abs(zoom - 1.1f) < .001f, "help_zoom_character_handled");
            showAbout();
            key(VK_ESCAPE);
            check(!informationView && doc == original &&
                      std::abs(scroll - std::clamp(originalScroll, 0.,
                                                   std::max(0., heights.total() - (height - top - bottom)))) <
                          1,
                  "switching_help_to_about_preserves_original_reading_position");
        }
        {
            // Exercise the same translation and dispatch sequence as the message loop.
            // Modifier state is local to this test thread and restored after every input.
            auto press = [&](HWND window, UINT vk, bool ctrl = false, bool shift = false, bool alt = false) {
                BYTE savedKeys[256]{}, state[256]{};
                GetKeyboardState(savedKeys);
                state[VK_CONTROL] = ctrl ? 0x80 : 0;
                state[VK_SHIFT] = shift ? 0x80 : 0;
                state[VK_MENU] = alt ? 0x80 : 0;
                SetKeyboardState(state);
                MSG input{};
                input.hwnd = window;
                input.message = WM_KEYDOWN;
                input.wParam = vk;
                input.lParam = 1 | (MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16);
                TranslateMessage(&input);
                DispatchMessageW(&input);
                MSG character{};
                while (PeekMessageW(&character, window, WM_CHAR, WM_CHAR, PM_REMOVE))
                    DispatchMessageW(&character);
                SetKeyboardState(savedKeys);
            };
            zoomBy(1);
            for (wchar_t symbol : {L'+', L'-'}) {
                SHORT mapping = VkKeyScanW(symbol);
                check(mapping != -1 && !(HIBYTE(mapping) & 6), "zoom_symbol_has_keyboard_mapping");
                if (mapping == -1 || (HIBYTE(mapping) & 6))
                    continue;
                press(hwnd, LOBYTE(mapping), false, (HIBYTE(mapping) & 1) != 0);
                check(std::abs(zoom - (symbol == L'+' ? 1.1f : 1.f)) < .001f,
                      symbol == L'+' ? "translated_main_keyboard_plus" : "translated_main_keyboard_minus");
            }
            press(hwnd, VK_ADD);
            check(std::abs(zoom - 1.1f) < .001f, "numeric_keypad_plus");
            press(hwnd, VK_SUBTRACT);
            check(zoom == 1.f, "numeric_keypad_minus");
            press(hwnd, VK_OEM_PLUS, true, true);
            check(std::abs(zoom - 1.1f) < .001f, "ctrl_plus_zooms_exactly_once");
            press(hwnd, VK_SUBTRACT, true);
            check(zoom == 1.f, "ctrl_keypad_minus_zooms_exactly_once");
            press(hwnd, VK_ADD, true);
            check(std::abs(zoom - 1.1f) < .001f, "ctrl_keypad_plus_zooms_exactly_once");
            press(hwnd, VK_OEM_MINUS, true);
            check(zoom == 1.f, "ctrl_minus_zooms_exactly_once");
            zoomBy(1.2f);
            press(hwnd, '0', true);
            check(zoom == 1.f, "ctrl_zero_still_resets_zoom");
            {
                BYTE savedKeys[256]{}, state[256]{};
                GetKeyboardState(savedKeys);
                state[VK_MENU] = 0x80;
                SetKeyboardState(state);
                SendMessageW(hwnd, WM_CHAR, L'+', 1);
                SendMessageW(hwnd, WM_CHAR, L'-', 1);
                SetKeyboardState(savedKeys);
                check(zoom == 1.f, "alt_characters_do_not_zoom");
            }
            SendMessageW(hwnd, WM_CHAR, L'=', 1);
            check(zoom == 1.f, "equals_is_not_a_zoom_alias");
            for (auto control : {buttons[0], zoomButtons[0], backButton}) {
                SetFocus(control);
                SendMessageW(control, WM_CHAR, L'+', 1);
                check(std::abs(zoom - 1.1f) < .001f, "control_focus_plus_zooms");
                SendMessageW(control, WM_CHAR, L'-', 1);
            }
            toggleSource();
            for (auto control : {hwnd, buttons[2], zoomButtons[0]}) {
                SetFocus(control);
                zoomBy(1);
                auto originalHeight = layout(0).parts.front().height;
                auto originalWidth = layout(0).width;
                for (wchar_t symbol : {L'+', L'-'}) {
                    SHORT mapping = VkKeyScanW(symbol);
                    if (mapping == -1 || (HIBYTE(mapping) & 6))
                        continue;
                    press(control, LOBYTE(mapping), false, (HIBYTE(mapping) & 1) != 0);
                    check(source && std::abs(zoom - (symbol == L'+' ? 1.1f : 1.f)) < .001f,
                          "source_translated_keyboard_zoom_once_with_document_or_control_focus");
                    auto &measured = layout(0);
                    check(symbol == L'+' ? measured.parts.front().height > originalHeight &&
                                               measured.width > originalWidth
                                         : std::abs(measured.parts.front().height - originalHeight) < .01f &&
                                               std::abs(measured.width - originalWidth) < .01f,
                          "source_keyboard_zoom_resizes_measured_text");
                }
                press(control, VK_ADD);
                check(std::abs(zoom - 1.1f) < .001f, "source_keypad_plus_zooms_once");
                press(control, VK_SUBTRACT);
                check(zoom == 1.f, "source_keypad_minus_zooms_once");
                press(control, VK_ADD, true);
                check(std::abs(zoom - 1.1f) < .001f, "source_ctrl_plus_zooms_once");
                press(control, VK_SUBTRACT, true);
                check(zoom == 1.f, "source_ctrl_minus_zooms_once");
                zoomBy(1.2f);
                press(control, '0', true);
                check(zoom == 1.f, "source_ctrl_zero_resets_zoom");
            }
            zoomBy(2.9f);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_ADD);
            check(zoom == 3.f, "source_repeated_plus_respects_upper_limit");
            zoomBy(.6f);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_SUBTRACT);
            check(zoom == .5f, "source_repeated_minus_respects_lower_limit");
            zoomBy(1);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_ADD);
            check(std::abs(zoom - 1.3f) < .001f, "source_repeated_plus_applies_one_step_per_character");
            showSearch();
            SetWindowTextW(search, L"");
            press(search, VK_ADD);
            press(search, VK_SUBTRACT);
            wchar_t sourceSearchSymbols[8]{};
            GetWindowTextW(search, sourceSearchSymbols, 8);
            check(std::wstring(sourceSearchSymbols) == L"+-" && std::abs(zoom - 1.3f) < .001f,
                  "source_find_accepts_zoom_symbols_without_zooming");
            key(VK_ESCAPE);
            toggleSource();
            check(!source && std::abs(zoom - 1.3f) < .001f, "view_toggle_preserves_shared_zoom");
            zoomBy(2.9f);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_ADD);
            check(zoom == 3.f, "repeated_plus_respects_upper_zoom_limit");
            zoomBy(.6f);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_SUBTRACT);
            check(zoom == .5f, "repeated_minus_respects_lower_zoom_limit");
            zoomBy(1);
            for (int i = 0; i < 3; ++i)
                press(hwnd, VK_ADD);
            check(std::abs(zoom - 1.3f) < .001f, "repeated_plus_applies_one_step_per_character");
            showSearch();
            SetWindowTextW(search, L"");
            press(search, VK_ADD);
            press(search, VK_SUBTRACT);
            SendMessageW(search, WM_CHAR, L'=', 1);
            wchar_t searchSymbols[8]{};
            GetWindowTextW(search, searchSymbols, 8);
            check(std::wstring(searchSymbols) == L"+-=" && std::abs(zoom - 1.3f) < .001f,
                  "find_accepts_zoom_symbols_without_zooming");
            key(VK_ESCAPE);
        }
        zoomBy(1.2f);
        check(zoom > 1.19f, "zoom");
        {
            auto original = doc;
            std::wstring paragraphs;
            for (int i = 0; i < 100; ++i)
                paragraphs += L"A short paragraph for zoom layout measurement.\n\n";
            doc = std::make_shared<Document>(parse(std::move(paragraphs)));
            resetLayout(false);
            bool stable = true;
            for (bool sourceView : {false, true}) {
                source = sourceView;
                if (source)
                    rawBlocks = sourceBlocks(doc->source());
                resetLayout(false);
                for (float factor : {.5f, .9f, 1.1f, 1.3f, 2.f, 3.f}) {
                    for (bool atEnd : {false, true}) {
                        zoomBy(factor == 3.f ? 2.9f : factor + .1f);
                        scroll = atEnd ? heights.total() : 0;
                        bars();
                        zoomBy(factor);
                        RedrawWindow(canvas, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                        double firstHeight = heights.total();
                        auto firstThumb = verticalThumb();
                        for (int i = 0; i < 20; ++i)
                            timer();
                        RedrawWindow(canvas, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
                        auto settledThumb = verticalThumb();
                        stable &= std::abs(heights.total() - firstHeight) < .001 &&
                                  std::abs(firstThumb.top - settledThumb.top) < .001f &&
                                  std::abs(firstThumb.bottom - settledThumb.bottom) < .001f;
                    }
                }
            }
            check(stable, "zoom_scrollbar_is_stable_after_first_frame");
            maxWidth = width + .001f;
            bars();
            check(maxWidth <= width && horizontal == 0,
                  "subpixel_overflow_does_not_show_horizontal_scrollbar");
            maxWidth = width + 100;
            horizontal = 50;
            bars();
            check(maxWidth > width && horizontal == 50, "real_horizontal_overflow_remains_scrollable");
            source = false;
            rawBlocks.clear();
            doc = std::move(original);
            zoomBy(1.2f);
        }
        {
            RECT client;
            GetClientRect(hwnd, &client);
            check(std::abs(height - (client.bottom / scale() - 12)) < .001f,
                  "zoom_preserves_full_document_viewport_height");
        }
        {
            wchar_t label[16]{};
            GetWindowTextW(zoomButtons[1], label, 16);
            check(zoomExpanded && top == 78 && IsWindowVisible(zoomButtons[0]) &&
                      std::wstring(label) == L"120%",
                  "zoom_overlay_shows_percentage_without_reducing_viewport");
            RECT zoomBounds, lastActionBounds, client;
            GetWindowRect(zoomButtons.back(), &zoomBounds);
            GetWindowRect(buttons[fullscreen ? 6 : 5], &lastActionBounds);
            MapWindowPoints(nullptr, hwnd, (POINT *)&zoomBounds, 2);
            GetClientRect(hwnd, &client);
            check(zoomBounds.bottom < (height + 3) * scale() && zoomBounds.right < (width + 3) * scale() &&
                      zoomBounds.bottom < client.bottom,
                  "zoom_overlay_clears_both_scrollbars");
            MapWindowPoints(hwnd, nullptr, (POINT *)&zoomBounds, 2);
            check(std::abs(zoomBounds.right - lastActionBounds.right) <= 1,
                  "zoom_overlay_aligns_with_right_toolbar_edge");
            auto lastControl = GetNextDlgTabItem(hwnd, nullptr, TRUE);
            check(nextTabControl(lastControl, false) == zoomButtons.front() &&
                      nextTabControl(zoomButtons.front(), false) == zoomButtons[1] &&
                      nextTabControl(zoomButtons.front(), true) == lastControl,
                  "floating_zoom_controls_remain_in_keyboard_tab_order");
            command(140);
            check(std::abs(zoom - 1.1f) < .001f, "zoom_minus_button");
            command(142);
            check(std::abs(zoom - 1.2f) < .001f, "zoom_plus_button");
            wchar_t resetLabel[16]{}, resetTip[256]{};
            GetWindowTextW(zoomButtons[1], resetLabel, 16);
            TOOLINFOW resetTool{sizeof(resetTool)};
            resetTool.hwnd = hwnd;
            resetTool.uId = (UINT_PTR)zoomButtons[1];
            resetTool.lpszText = resetTip;
            SendMessageW(tooltip, TTM_GETTEXTW, 256, (LPARAM)&resetTool);
            check(std::wstring(resetLabel) == L"120%" && !GetDlgItem(zoomPanel, 143) &&
                      std::wstring(resetTip) == L"Reset zoom to 100% (Ctrl+0)",
                  "zoom_percentage_has_reset_tooltip_without_duplicate_button");
            command(141);
            check(zoom == 1.f, "zoom_percentage_resets_to_actual_size");
            zoomUntil = 0;
            message(WM_TIMER, 12, 0);
            zoomFadeStarted = GetTickCount64() - 200;
            zoomFade();
            check(!zoomExpanded && top == 78 && !IsWindowVisible(zoomButtons[0]),
                  "zoom_group_fades_away_at_actual_size");
            zoomBy(1.2f);
        }
        toggleFullscreen();
        break;
    case 3:
        check(fullscreen && !(GetWindowLongW(hwnd, GWL_STYLE) & WS_CAPTION), "borderless_fullscreen");
        visibility(false);
        check(!IsWindowVisible(buttons[0]), "fullscreen_controls_hide");
        zoomFadeStarted = GetTickCount64() - 200;
        zoomFade();
        check(!IsWindowVisible(zoomButtons[0]), "zoom_group_hides_with_fullscreen_toolbar");
        POINT pointer;
        GetCursorPos(&pointer);
        ScreenToClient(hwnd, &pointer);
        message(WM_MOUSEMOVE, 0, MAKELPARAM(pointer.x, pointer.y));
        check(!showControls && !IsWindowVisible(buttons[0]),
              "synthetic_mousemove_does_not_reveal_hidden_toolbar");
        visibility(true);
        check(IsWindowVisible(buttons[0]) != FALSE, "fullscreen_controls_reveal");
        {
            bool fileLaunch = launchedWithFile;
            launchedWithFile = false;
            key(VK_ESCAPE);
            check(!fullscreen, "escape_restores_window_without_command_line_document");
            launchedWithFile = fileLaunch;
        }
        zoomBy(1);
        showSearch();
        {
            unsigned forwarded = 0;
            RemoveWindowSubclass(search, childProc, 1);
            SetWindowSubclass(search, searchCharProbe, 2, (DWORD_PTR)&forwarded);
            SetWindowSubclass(search, childProc, 1, (DWORD_PTR)this);
            auto before = findGeneration;
            SendMessageW(search, WM_CHAR, L'\r', 0);
            SendMessageW(search, WM_CHAR, L'\n', 0);
            check(forwarded == 0 && before == findGeneration,
                  "search_enter_characters_never_reach_beeping_native_edit_or_navigate_twice");
            SendMessageW(search, WM_CHAR, L'Z', 0);
            check(forwarded == 1, "search_printable_characters_still_reach_native_edit");
            RemoveWindowSubclass(search, searchCharProbe, 2);
        }
        {
            RECT input, control;
            GetWindowRect(search, &input);
            GetWindowRect(buttons[0], &control);
            check(std::abs(input.top + input.bottom - control.top - control.bottom) <= 2,
                  "search_text_box_vertically_centered");
            wchar_t hint[128]{};
            SendMessageW(search, EM_GETCUEBANNER, (WPARAM)hint, 128);
            check(std::wstring(hint) == L"Find in document", "search_hint_available_on_focus");
        }
        SetWindowTextW(search, L"Voltura");
        find(false);
        break;
    case 4:
        if (!searchMatch || !countReady) {
            --verifyStage;
            return;
        }
        check(caret > anchor && doc->text.substr(anchor, caret - anchor) == L"Voltura", "async_search");
        {
            std::atomic_bool cancel = false;
            auto expected = countMatches(doc->text, L"Voltura", 0, cancel).total;
            check(searchTotal == expected && searchStatus == L"1/" + std::to_wstring(expected),
                  "background_count_shows_current_match_and_total");
            check(!showSearchHint(), "search_shortcut_hint_only_for_multiple_hits_with_room");
            verificationCountGeneration = countGeneration;
            find(true);
        }
        break;
    case 5:
        if (!searchMatch || searchIndex != 1) {
            --verifyStage;
            return;
        }
        check(countReady && countGeneration == verificationCountGeneration &&
                  searchStatus ==
                      std::to_wstring(searchTotal > 1 ? 2 : 1) + L"/" + std::to_wstring(searchTotal),
              "next_match_updates_ordinal_without_recounting");
        find(true, true);
        break;
    case 6:
        if (searchIndex != 0) {
            --verifyStage;
            return;
        }
        check(countGeneration == verificationCountGeneration &&
                  searchStatus == L"1/" + std::to_wstring(searchTotal),
              "previous_match_updates_ordinal_without_recounting");
        {
            auto savedAnchor = anchor, savedCaret = caret;
            auto savedScroll = scroll;
            countResult(std::make_unique<CountResult>(
                CountResult{countGeneration - 1, generation, source, {999, 0}, false}));
            check(searchTotal != 999 && anchor == savedAnchor && caret == savedCaret && scroll == savedScroll,
                  "stale_count_cannot_change_current_search_or_position");
        }
        {
            auto staleGeneration = findGeneration;
            auto staleCountGeneration = countGeneration;
            SetWindowTextW(search, L"");
            find(false);
            searchResult(
                std::make_unique<SearchResult>(SearchResult{staleGeneration, generation, source, 0, 7}));
            countResult(std::make_unique<CountResult>(
                CountResult{staleCountGeneration, generation, source, {12, 0}, false}));
            check(!searchMatch && anchor == 0 && caret == 0 && searchStatus.empty(),
                  "cleared_search_rejects_pending_result");
            auto dismissedGeneration = findGeneration;
            key(VK_ESCAPE);
            searchResult(
                std::make_unique<SearchResult>(SearchResult{dismissedGeneration, generation, source, -1, 7}));
            check(!searching && notice != L"No matches" && findGeneration != dismissedGeneration,
                  "dismissed_search_rejects_pending_result");
        }
        {
            countActive = true;
            countStarted = countReady = true;
            searchTotal = 12;
            searchMatch = true;
            searchIndex = 2;
            refreshSearchStatus();
            check(searchStatus == L"3/12", "search_status_formats_current_and_total");
            searchIndex = 12;
            refreshSearchStatus();
            check(searchStatus == L"1/12", "search_status_wraps_forward");
            searchIndex = -1;
            refreshSearchStatus();
            check(searchStatus == L"12/12", "search_status_wraps_backwards");
            auto savedWidth = width;
            width = 460;
            check(!showSearchHint(), "shortcut_hint_yields_space_in_narrow_window");
            width = savedWidth;
            searchTotal = 1;
            check(!showSearchHint(), "shortcut_hint_hidden_for_single_match");
            cancelSearch();
            searchResult(
                std::make_unique<SearchResult>(SearchResult{findGeneration, generation, source, -1, 7}));
            check(searchStatus == L"0/0" && !searchMatch && !showSearchHint(),
                  "no_results_show_zero_count_without_shortcut_hint");
            cancelSearch();
        }
        {
            auto original = doc;
            auto savedRaw = std::move(rawBlocks);
            auto savedZoom = zoom;
            doc = std::make_shared<Document>(parse(L"```\n" + std::wstring(40, L'\n') + L"target\n" +
                                                   std::wstring(100, L'\n') + L"```\n"));
            for (bool raw : {false, true}) {
                source = raw;
                if (raw)
                    rawBlocks = sourceBlocks(doc->source());
                for (float factor : {.5f, 1.f, 3.f}) {
                    zoom = factor;
                    resetLayout(false);
                    uint32_t position = (uint32_t)text().find(L"target");
                    auto index = blockAtPosition(blocks(), position);
                    auto &l = layout(index);
                    auto &part = l.parts.front();
                    FLOAT x, y;
                    DWRITE_HIT_TEST_METRICS metrics{};
                    part.layout->HitTestTextPosition(position - part.start, FALSE, &x, &y, &metrics);
                    jump(position, true);
                    double gap = heights.before(index) + part.y + y - scroll;
                    check(std::abs(gap - 2 * metrics.height) < .01,
                          "search_match_keeps_two_rows_of_context_at_each_zoom");
                    jump(part.start, true);
                    check(scroll == 0, "first_line_match_clamps_context_to_document_start");
                }
            }
            doc = original;
            source = false;
            rawBlocks = std::move(savedRaw);
            zoom = savedZoom;
            resetLayout(false);
        }
        searchMatch = false;
        anchor = caret = 0;
        paintTimes.clear();
        SetTimer(hwnd, 10, 16, nullptr);
        break;
    default:
        if (!scrollFrames)
            for (auto count : buttonPaints)
                toolbarBeforeScroll += count;
        if (scrollFrames++ < 90) {
            scrollTo(scrollFrames % 45 / 44. * std::max(0., heights.total() - (height - top - bottom)));
            return;
        }
        if (!verificationReload) {
            uint64_t total = 0;
            for (auto count : buttonPaints)
                total += count;
            check(total == toolbarBeforeScroll, "toolbar_not_repainted_by_scrolling");
            toolbarBeforeReload = total;
            spinnerBeforeReload = spinnerPaints;
            verificationReload = true;
            open(doc->path);
            return;
        }
        if (loading)
            return;
        {
            uint64_t total = 0;
            for (auto count : buttonPaints)
                total += count;
            check(total == toolbarBeforeReload, "toolbar_not_repainted_by_loading");
            if (doc->source().size() > 1024 * 1024)
                check(spinnerPaints > spinnerBeforeReload + 1, "spinner_animates_in_isolated_region");
        }
        check(std::isfinite(scroll) && scroll >= 0 &&
                  scroll <= std::max(0., heights.total() - (height - top - bottom)),
              "scroll_bounds");
        auto thumb = verticalThumb();
        check(std::isfinite(thumb.top) && thumb.bottom >= thumb.top, "themed_thumb_geometry");
        check(heights.total() <= height - top - bottom ||
                  (scrollbarAt(width + 6, top + 10) == 1 &&
                   documentCursor(width + 6, top + 10) == LoadCursorW(nullptr, IDC_ARROW)),
              "vertical_scrollbar_uses_arrow_cursor");
        {
            anchor = 0;
            caret = (uint32_t)text().size();
            beginEdit(true);
            finishEdit();
            check(anchor == 0 && caret == 0 && doc && doc->text.empty(),
                  "new_draft_finish_resets_reader_selection");
            key(VK_LEFT);
            check(caret == 0, "shorter_document_navigation_stays_in_bounds");
        }
        {
            auto samples = paintTimes;
            std::sort(samples.begin(), samples.end());
            double mean = 0;
            for (auto v : samples)
                mean += v;
            mean /= std::max<size_t>(1, samples.size());
            double p95 = samples.empty() ? 0 : samples[(samples.size() - 1) * 95 / 100];
            std::ofstream out(std::filesystem::path(verifyFile), std::ios::app);
            out << "{\"passed\":" << (checksPassed ? "true" : "false")
                << ",\"scroll_paint_samples\":" << samples.size() << ",\"paint_mean_ms\":" << mean
                << ",\"paint_p95_ms\":" << p95 << "}\n";
        }
        KillTimer(hwnd, 10);
        if (verifyCloseFullscreen) {
            toggleFullscreen();
            check(fullscreen && IsWindowVisible(buttons[6]), "fullscreen_close_icon_visible");
            command(107);
            check(!IsWindow(hwnd), "fullscreen_x_closes_process_without_restoring_window");
        } else {
            key(VK_ESCAPE);
            check(!IsWindow(hwnd), "escape_closes_normal_window");
        }
        break;
    }
}
