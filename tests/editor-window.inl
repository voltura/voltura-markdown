// Included only by the instrumented editor, with access to its native commands.
#ifndef VMD_TESTING
#error "Editor verification belongs only in the test builds"
#endif
#include "test-keyboard.h"
void Editor::verify(const std::filesystem::path &testFolder) {
    TestKeyboard neutralKeys;
    auto require = [](bool value, const char *message) {
        if (!value)
            throw std::runtime_error(message);
    };
    position(78);
    RedrawWindow(panel, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
    struct ToolbarActivity {
        unsigned hides = 0, moves = 0, paints = 0;
    } activity;
    auto watchToolbar = [](HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR,
                           DWORD_PTR data) -> LRESULT {
        auto &counts = *(ToolbarActivity *)data;
        if (message == WM_SHOWWINDOW && !wp)
            ++counts.hides;
        if (message == WM_WINDOWPOSCHANGED) {
            auto &position = *(WINDOWPOS *)lp;
            if (!(position.flags & SWP_NOMOVE) || !(position.flags & SWP_NOSIZE))
                ++counts.moves;
        }
        if (message == WM_PAINT)
            ++counts.paints;
        return DefSubclassProc(window, message, wp, lp);
    };
    for (auto button : buttons)
        require(SetWindowSubclass(button, watchToolbar, 42, (DWORD_PTR)&activity) != FALSE,
                "watch toolbar refresh activity");
    for (int refresh = 0; refresh < 3; ++refresh) {
        position(78);
        for (auto button : buttons)
            UpdateWindow(button);
    }
    for (auto button : buttons)
        RemoveWindowSubclass(button, watchToolbar, 42);
    require(activity.hides == 0, "preview layout keeps toolbar buttons visible");
    require(activity.moves == 0, "preview layout keeps toolbar geometry stable");
    require(activity.paints == 0, "preview layout does not repaint unchanged toolbar buttons");
    paintLineNumbers();
    auto gutterPaints = lineNumberPaints;
    for (int refresh = 0; refresh < 20; ++refresh)
        paintScrollbars(input);
    require(lineNumberPaints == gutterPaints, "unchanged scrollbar refreshes do not repaint line numbers");
    // Exercise parent-owned tracks without involving document parsing or undo.
    std::wstring overflow;
    for (int i = 0; i < 150; ++i)
        overflow += std::wstring(200, L'x') + L"\r";
    updating = true;
    SetWindowTextW(input, overflow.c_str());
    struct ScrollPaintProbe {
        Editor *editor;
        unsigned calls = 0;
        bool clipped = true;
    } scrollPaint{this};
    auto watchScroll = [](HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR,
                          DWORD_PTR data) -> LRESULT {
        auto &probe = *(ScrollPaintProbe *)data;
        if (message == EM_SETSCROLLPOS || message == EM_LINESCROLL || message == WM_MOUSEWHEEL) {
            ++probe.calls;
            auto region = CreateRectRgn(0, 0, 0, 0);
            probe.clipped &= GetWindowRgn(window, region) != ERROR;
            for (int axis : {SB_VERT, SB_HORZ}) {
                auto track = probe.editor->scrollTrack(window, axis);
                probe.clipped &=
                    !PtInRegion(region, (track.left + track.right) / 2, (track.top + track.bottom) / 2);
            }
            DeleteObject(region);
        }
        return DefSubclassProc(window, message, wp, lp);
    };
    // Observe clipping at the native scroll handler, before any themed repaint.
    RemoveWindowSubclass(input, inputProc, 1);
    require(SetWindowSubclass(input, watchScroll, 43, (DWORD_PTR)&scrollPaint) != FALSE,
            "watch native scrollbar painting");
    require(SetWindowSubclass(input, inputProc, 1, (DWORD_PTR)this) != FALSE,
            "restore editor above scrollbar clipping probe");
    for (bool night : {true, false}) {
        theme(night, 96);
        for (int axis : {SB_VERT, SB_HORZ}) {
            SCROLLINFO info{sizeof(info), SIF_ALL};
            require(GetScrollInfo(input, axis, &info) && info.nMax > (int)info.nPage,
                    "source has scrollable themed track");
            auto thumb = scrollThumb(input, axis);
            auto sampleThumb = [&](RECT rectangle) {
                HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
                RECT bounds{};
                GetWindowRect(input, &bounds);
                auto bitmap =
                    CreateCompatibleBitmap(screen, bounds.right - bounds.left, bounds.bottom - bounds.top);
                auto old = SelectObject(dc, bitmap);
                paintScrollbars(input, dc);
                auto color = GetPixel(dc, (rectangle.left + rectangle.right) / 2,
                                      (rectangle.top + rectangle.bottom) / 2);
                SelectObject(dc, old);
                DeleteObject(bitmap);
                DeleteDC(dc);
                ReleaseDC(nullptr, screen);
                return color;
            };
            auto color = sampleThumb(thumb);
            require(color == (night ? RGB(146, 158, 175) : RGB(102, 117, 138)),
                    "source scrollbar matches reader muted palette");
            RECT bounds{};
            GetWindowRect(input, &bounds);
            POINT start{bounds.left + (thumb.left + thumb.right) / 2,
                        bounds.top + (thumb.top + thumb.bottom) / 2};
            ScreenToClient(panel, &start);
            SendMessageW(panel, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start.x, start.y));
            auto track = scrollTrack(input, axis);
            POINT end{bounds.left + track.right, bounds.top + track.bottom};
            ScreenToClient(panel, &end);
            SendMessageW(panel, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(end.x, end.y));
            GetScrollInfo(input, axis, &info);
            require(info.nPos > info.nMin, "themed scrollbar drag scrolls source");
            thumb = scrollThumb(input, axis);
            color = sampleThumb(thumb);
            require(color == (night ? RGB(144, 185, 255) : RGB(39, 95, 199)),
                    "dragged scrollbar matches reader accent palette");
            SendMessageW(panel, WM_LBUTTONUP, 0, MAKELPARAM(end.x, end.y));
            require(!scrollWindow && GetCapture() != panel, "parent-owned scrollbar releases capture");
            if (axis == SB_VERT) {
                for (int boundary : {SB_TOP, SB_BOTTOM}) {
                    SendMessageW(input, WM_VSCROLL, boundary, 0);
                    UpdateWindow(input);
                    paintLineNumbers();
                    auto boundaryPaints = lineNumberPaints;
                    auto boundaryScrollbarPaints = scrollbarPaints;
                    for (int wheel = 0; wheel < 12; ++wheel) {
                        SendMessageW(input, WM_MOUSEWHEEL,
                                     MAKEWPARAM(0, boundary == SB_TOP ? WHEEL_DELTA : -WHEEL_DELTA), 0);
                        UpdateWindow(input);
                    }
                    require(lineNumberPaints == boundaryPaints,
                            "wheel input at source edges does not repaint unchanged line numbers");
                    require(scrollbarPaints == boundaryScrollbarPaints,
                            "wheel input at source edges does not repaint unchanged scrollbars");
                }
            }
            POINT origin{};
            SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&origin);
            SendMessageW(input, EM_LINESCROLL, 0, 2);
            SendMessageW(input, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
            SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&origin);
        }
    }
    RemoveWindowSubclass(input, watchScroll, 43);
    require(scrollPaint.calls >= 16 && scrollPaint.clipped,
            "native scrollbar regions remain invisible inside every scroll handler");
    SetWindowTextW(input, L"");
    SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
    updating = false;
    {
        captureText();
        CHARRANGE start{0, 0};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&start);
        SendMessageW(input, WM_CHAR, L'a', 1);
        require(modified() && headerTitle().ends_with(L" *"), "first keystroke marks the draft dirty");
        auto countWrites = [](HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR,
                              DWORD_PTR data) -> LRESULT {
            if (msg == WM_SETTEXT)
                ++*reinterpret_cast<unsigned *>(data);
            return DefSubclassProc(window, msg, wp, lp);
        };
        unsigned writes = 0;
        for (auto control : {owner, buttons[8]})
            require(SetWindowSubclass(control, countWrites, 44, (DWORD_PTR)&writes) != FALSE,
                    "observe editing label writes");
        SendMessageW(input, WM_CHAR, L'b', 1);
        captureText();
        SendMessageW(input, WM_CHAR, L'c', 1);
        captureText();
        for (auto control : {owner, buttons[8]})
            RemoveWindowSubclass(control, countWrites, 44);
        require(writes == 0 && cachedText == L"abc",
                "typing never rewrites unchanged window and warning labels");
        setVisible(false);
        SetWindowTextW(owner, L"Information");
        setVisible(true);
        require(windowText(owner) == headerTitle() + L" — Voltura Markdown",
                "returning from information restores a modified caption");
        SetWindowTextW(input, L"");
        SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
        captureText();
        require(!modified() && !headerTitle().ends_with(L" *"),
                "restoring saved text clears the header marker");
    }
    replace(insertMarkdown(L"", 0, 0, Insert::Bold));
    captureText();
    require(cachedText == L"**bold text**", "native helper inserts plain Markdown");
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText.empty() && !modified(), "helper single undo restores clean draft");
    SendMessageW(input, EM_REDO, 0, 0);
    captureText();
    require(cachedText == L"**bold text**", "helper redo");
    replace(insertMarkdown(cachedText, cachedText.size(), cachedText.size(), Insert::Table, 2, 2));
    captureText();
    require(cachedText.find(L"\n\n| Header 1 | Header 2 |") != cachedText.npos, "native multiline insertion");
    check(true);
    auto deadline = GetTickCount64() + 10000;
    while (!preview && GetTickCount64() < deadline) {
        poll();
        Sleep(1);
    }
    require(preview && rendered && !rendered->blocks.empty(), "async draft preview");
    togglePreview();
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText == L"**bold text**", "preview preserves undo history");
    auto retained = cachedText;
    theme(true, 216);
    captureText();
    require(cachedText == retained, "theme and DPI preserve draft");
    theme(false, 96);
    highlight();
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText.empty(), "theme and highlighting do not add undo entries");
    SendMessageW(input, EM_REDO, 0, 0);
    captureText();
    require(cachedText == retained, "highlight preserves redo history");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"Title\r\n=====\r\n\r\nAfter");
    SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
    CHARRANGE headingCaret{2, 2};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&headingCaret);
    insert(Insert::Heading, 0);
    captureText();
    require(cachedText == L"Title\n\nAfter", "058 native Normal text removes the Setext underline");
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText == L"Title\n=====\n\nAfter", "058 heading conversion is one undo operation");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"# Title\r\n---");
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&headingCaret);
    insert(Insert::Heading, 0);
    captureText();
    require(cachedText == L"Title\n\n---",
            "061 native Normal text separates a following rule from the converted paragraph");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"Before\r\n\r\n![](image.png)\r\nTitle\r\n===\r\n\r\n#");
    captureText();
    headings = sourceOutline(cachedText);
    outlineRevision = revision;
    require(headings.size() == 2, "059 native outline includes a text-free heading");
    sourceAtHeading(0);
    CHARRANGE outlineCaret{};
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&outlineCaret);
    require(outlineCaret.cpMin == 8 && outlineCaret.cpMax == 8,
            "059 outline navigation targets the first line of an image-led heading");
    sourceAtHeading(1);
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&outlineCaret);
    require((size_t)outlineCaret.cpMin == cachedText.find(L'#'),
            "059 outline navigation targets the empty heading marker");
    for (bool night : {false, true}) {
        theme(night, 96);
        auto outlineRows = sourceOutline(L"# Before\tAfter\n");
        std::wstring expectedLabel = L"Before After";
        MEASUREITEMSTRUCT actual{}, expected{};
        actual.itemData = (ULONG_PTR)&outlineRows[0].title;
        expected.itemData = (ULONG_PTR)&expectedLabel;
        measureMenu(actual);
        measureMenu(expected);
        require(actual.itemWidth == expected.itemWidth && actual.itemHeight == expected.itemHeight,
                "060 native outline sizing does not allocate a shortcut badge for heading tabs");
    }
    theme(false, 96);
    {
        struct KeyboardState {
            BYTE saved[256]{};
            KeyboardState() {
                GetKeyboardState(saved);
            }
            ~KeyboardState() {
                SetKeyboardState(saved);
            }
        } keyboard;
        BYTE keys[256]{};
        keys[VK_SHIFT] = 0x80;
        SetKeyboardState(keys);
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"");
        SetFocus(input);
        const std::wstring sample =
            L"# test\n\n```json\n{\n\t\"sip\": \"sop\",\n\t\"hip: \"hop\"\n}\n```\n\nsdfdf\n";
        for (auto character : sample) {
            if (character == L'\n')
                SendMessageW(input, WM_KEYDOWN, VK_RETURN, 1);
            SendMessageW(input, WM_CHAR, character == L'\n' ? L'\r' : character, 1);
        }
        captureText();
        require(cachedText == sample, "Shift+Enter inserts Markdown source newlines");
        auto typed = parse(cachedText);
        require(typed.blocks.size() == 3 && typed.blocks[1].kind == Kind::Code,
                "Shift+Enter JSON fence parses as a code block rather than inline code");
        auto count = SendMessageW(input, EM_GETLINECOUNT, 0, 0);
        require(count == 11, "Shift+Enter keeps source line numbers aligned");
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"- item");
        CHARRANGE selection{6, 6};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selection);
        SendMessageW(input, WM_KEYDOWN, VK_RETURN, 1);
        SendMessageW(input, WM_CHAR, L'\r', 1);
        captureText();
        require(cachedText == L"- item\n", "Shift+Enter does not continue list markers");
        SendMessageW(input, EM_UNDO, 0, 0);
        captureText();
        require(cachedText == L"- item", "Shift+Enter newline supports undo");
        selection = {2, 6};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selection);
        SendMessageW(input, WM_KEYDOWN, VK_RETURN, 1);
        SendMessageW(input, WM_CHAR, L'\r', 1);
        captureText();
        require(cachedText == L"- \n", "Shift+Enter replaces the selection with a source newline");
    }
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"    alpha");
    SetFocus(input);
    CHARRANGE outdentCaret{6, 6};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&outdentCaret);
    require(tab(true), "043 native Shift+Tab handles an unselected line");
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&outdentCaret);
    require(outdentCaret.cpMin == 2 && outdentCaret.cpMax == 2,
            "043 Shift+Tab preserves a collapsed caret rather than selecting the line");
    SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)L"X");
    captureText();
    require(cachedText == L"alXpha", "043 typing after outdent retains the rest of the line");
    for (auto line : {L"alpha", L"    alpha", L"\talpha"}) {
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)line);
        outdentCaret = {0, 0};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&outdentCaret);
        require(tab(true), "043 Shift+Tab handles a caret before indentation");
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&outdentCaret);
        require(outdentCaret.cpMin == 0 && outdentCaret.cpMax == 0,
                "043 outdent clamps the caret without creating a selection");
    }
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"- item");
    captureText();
    CHARRANGE end{6, 6};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(smartEnter(), "native smart list Enter");
    captureText();
    require(cachedText == L"- item\n- ", "native list marker continuation");
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText == L"- item", "smart Enter is one undo step");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"- ");
    end = {2, 2};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(smartEnter(), "045 empty list item Enter is handled");
    captureText();
    require(cachedText.empty(), "045 Enter on an empty list item exits the list");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"- \nFollowing");
    end = {2, 2};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(smartEnter(), "045 empty list item before another paragraph is handled");
    captureText();
    require(cachedText == L"\nFollowing", "045 exiting a list preserves the following paragraph");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"> - ");
    end = {4, 4};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(smartEnter(), "045 empty quoted list item is handled");
    captureText();
    require(cachedText == L"> ", "045 exiting a quoted list retains the quote");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"* * *");
    end = {5, 5};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(!smartEnter(), "044 thematic break Enter stays native");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"> * * *");
    end = {7, 7};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(smartEnter(), "044 quoted thematic break continues its quote");
    captureText();
    require(cachedText == L"> * * *\n> ", "044 thematic break does not create a list marker");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"```\n- literal");
    captureText();
    end = {13, 13};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&end);
    require(!smartEnter(), "smart Enter does not change fenced code");
    for (auto source : {L"> ```\n> - literal", L"- ```\n  - literal", L"```text\n- ```\n- literal",
                        L"-\t```\n\t- literal"}) {
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)source);
        captureText();
        CHARRANGE at{(LONG)cachedText.size(), (LONG)cachedText.size()};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&at);
        require(!smartEnter(), "container-aware code continuation safety");
    }
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"a A aa");
    captureText();
    wcscpy_s(findBuffer.data(), findBuffer.size(), L"a");
    wcscpy_s(replaceBuffer.data(), replaceBuffer.size(), L"aa");
    findAction(FR_REPLACEALL | FR_WHOLEWORD | FR_DOWN);
    deadline = GetTickCount64() + 10000;
    while (auxiliary && GetTickCount64() < deadline) {
        toolsPoll();
        Sleep(1);
    }
    captureText();
    require(cachedText == L"aa aa aa", "native asynchronous Replace All");
    SendMessageW(input, EM_UNDO, 0, 0);
    captureText();
    require(cachedText == L"a A aa", "Replace All is one undo step");
    auto longLine = L"```cpp\n" + std::wstring(40000, L'x') + L" const value = 42;\n```";
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)longLine.c_str());
    captureText();
    check();
    deadline = GetTickCount64() + 10000;
    while (checkedRevision != revision && GetTickCount64() < deadline) {
        poll();
        Sleep(1);
    }
    auto keyword = longLine.find(L"const");
    CHARRANGE keywordRange{(LONG)keyword, (LONG)(keyword + 5)};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&keywordRange);
    SendMessageW(input, EM_SCROLLCARET, 0, 0);
    POINTL keywordPoint{};
    SendMessageW(input, (WM_USER + 38), (WPARAM)&keywordPoint, (LPARAM)keyword);
    POINT view{};
    SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&view);
    view.x += std::max(0L, keywordPoint.x - 100);
    SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&view);

    highlight();
    CHARFORMAT2W highlighted{sizeof(highlighted)};
    SendMessageW(input, EM_GETCHARFORMAT, SCF_SELECTION, (LPARAM)&highlighted);

    require(highlighted.crTextColor == RGB(39, 95, 199),
            "highlighting follows horizontal scrolling beyond 32K columns");
    auto imageJob = std::make_shared<Auxiliary>();
    imageJob->kind = Auxiliary::Image;
    imageJob->done = true;
    auxiliary = imageJob;
    saving = true;
    toolsPoll();
    require(auxiliary == imageJob, "image completion waits for active save");
    saving = false;
    auxiliary.reset();
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"abc");
    captureText();
    {
        // Simulate partial native reads and writes without exhausting system memory.
        auto shortTransfer = [](HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) -> LRESULT {
            if (msg == EM_REPLACESEL && wcscmp((const wchar_t *)lp, L"xyz") == 0)
                return 0; // Refused rewrite with the same length as the existing draft.
            if ((msg == EM_SETTEXTEX || msg == EM_REPLACESEL) &&
                wcscmp((const wchar_t *)lp, L"replacement") == 0)
                return DefSubclassProc(window, msg, wp, (LPARAM)L"part");
            auto value = DefSubclassProc(window, msg, wp, lp);
            return msg == EM_GETTEXTEX && value > 0 ? value - 1 : value;
        };
        require(SetWindowSubclass(input, shortTransfer, 43, 0) != FALSE, "intercept native transfers");
        bool failed = false;
        try {
            setSourceText(L"replacement");
        } catch (const std::runtime_error &) {
            failed = true;
        }
        require(failed && !updating && cachedText == L"abc" && windowText(input) == cachedText,
                "partial document load restores the previous draft");
        require(!applySavedSource(L"replacement") && !updating && windowText(input) == cachedText,
                "partial Save As link rewrite keeps the original draft and reports failure");
        require(!applySavedSource(L"xyz") && !updating && windowText(input) == cachedText,
                "refused same-length Save As rewrite cannot mark the original draft as saved");
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"changed");
        failed = false;
        try {
            captureText();
        } catch (const std::runtime_error &) {
            failed = true;
        }
        RemoveWindowSubclass(input, shortTransfer, 43);
        require(failed && !textCurrent && cachedText == L"abc" && modified(),
                "partial editor capture cannot become the saved draft");
        captureText();
        require(cachedText == L"changed", "failed capture can be retried");
        require(applySavedSource(L"new\nΩx\n"), "same-length rewrite with a trailing newline");
        SendMessageW(input, EM_UNDO, 0, 0);
        require(windowText(input) == L"changed", "one undo restores the previous link text");
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"abc");
        captureText();
    }
    {
        auto oldLimit = SendMessageW(input, EM_GETLIMITTEXT, 0, 0);
        SendMessageW(input, EM_EXLIMITTEXT, 0, 4);
        bool failed = false;
        try {
            replace({1, 1, L"insert", 0, 0});
        } catch (const std::runtime_error &) {
            failed = true;
        }
        SendMessageW(input, EM_EXLIMITTEXT, 0, oldLimit);
        require(failed && windowText(input) == L"abc", "oversize helper cannot truncate the selection");
    }
    CHARRANGE overtypeAt{1, 1};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&overtypeAt);
    SendMessageW(input, WM_KEYDOWN, VK_INSERT, 0);
    SendMessageW(input, WM_CHAR, L'X', 1);
    captureText();
    require(cachedText == L"aXc" && cachedText == editText(windowText(input)),
            "native overtype cannot corrupt cached source");
    wchar_t tempFolder[32768]{}, tempFile[32768]{};
    GetTempPathW(32768, tempFolder);
    require(GetTempFileNameW(tempFolder, L"vmd", 0, tempFile) != 0, "overtype test fixture");
    auto beforeOverwrite = readBaseline(tempFile);
    auto written = saveDraft(tempFile, cachedText, beforeOverwrite, beforeOverwrite);
    DeleteFileW(tempFile);
    require(written.status == SaveResult::Saved && written.baseline.bytes == "aXc",
            "overtype saves exact native text");
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"abcdef");
    captureText();
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&overtypeAt);
    SendMessageW(input, WM_CHAR, 9, 1);
    captureText();
    require(cachedText == L"a\tcdef" && cachedText == editText(windowText(input)),
            "native overtype tab cannot corrupt cached source");
    require(GetTempFileNameW(tempFolder, L"vmd", 0, tempFile) != 0, "overtype tab fixture");
    beforeOverwrite = readBaseline(tempFile);
    written = saveDraft(tempFile, cachedText, beforeOverwrite, beforeOverwrite);
    DeleteFileW(tempFile);
    require(written.status == SaveResult::Saved && written.baseline.bytes == "a\tcdef",
            "overtype tab saves exact native text");
    SendMessageW(input, WM_KEYDOWN, VK_INSERT, 0);
    SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"α😀\nOne\nTwo\n");
    captureText();
    uint32_t random = 17;
    for (unsigned round = 0; round < 20; ++round) {
        for (unsigned step = 0; step < 20; ++step) {
            auto actual = editText(windowText(input));
            random = random * 1664525 + 1013904223;
            size_t start = random % (actual.size() + 1);
            random = random * 1664525 + 1013904223;
            size_t editEnd = std::min(actual.size(), start + random % 4);
            CHARRANGE selection{(LONG)start, (LONG)editEnd};
            SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selection);
            const wchar_t *parts[] = {L"å😀\n", L"x", L"", L"\r\n"};
            if (step % 4 == 0)
                SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)parts[(round + step) % 4]);
            else if (step % 4 == 1)
                SendMessageW(input, WM_CHAR, L'å', 1);
            else if (step % 4 == 2) {
                SendMessageW(input, WM_CHAR, 0xd83d, 1);
                SendMessageW(input, WM_CHAR, 0xde00, 1);
            } else {
                SendMessageW(input, WM_CHAR, 13, 1);
                SendMessageW(input, WM_CHAR, 8, 1);
            }
            if (step == 19 && round % 3 == 0)
                SendMessageW(input, EM_UNDO, 0, 0);
        }
        captureText();
        require(
            cachedText == editText(windowText(input)),
            "incremental captures match native text after mixed Unicode, newline, deletion and undo edits");
    }
    {
        struct KeyboardRestore {
            BYTE state[256]{};
            KeyboardRestore() {
                GetKeyboardState(state);
            }
            ~KeyboardRestore() {
                SetKeyboardState(state);
            }
        } keyboard;
        BYTE keys[256]{};
        keys[VK_CONTROL] = keys[VK_LCONTROL] = keys[VK_SHIFT] = keys[VK_LSHIFT] = 0x80;
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"heading");
        SetKeyboardState(keys);
        SendMessageW(input, WM_KEYDOWN, '3', 0);
        SendMessageW(input, WM_CHAR, L'#', 0);
        captureText();
        require(cachedText == L"### heading", "heading shortcut consumes its translated character");
        keys[VK_MENU] = keys[VK_RMENU] = 0x80;
        SetKeyboardState(keys);
        require(!key('E') && !key('2'), "AltGr combinations remain available for typing");
    }
    {
        SendMessageW(input, WM_SETTEXT, 0, (LPARAM)L"Find find\nOther Find");
        captureText();
        auto originalText = cachedText;
        SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
        CHARRANGE selected{0, 0};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selected);
        SendMessageW(input, WM_CHAR, L'X', 1);
        captureText();
        auto before = cachedText;
        auto oldRevision = revision;
        auto dirty = SendMessageW(input, EM_GETMODIFY, 0, 0);
        auto canUndo = SendMessageW(input, EM_CANUNDO, 0, 0);
        std::atomic_bool cancel = false;
        auto hits = std::make_shared<MatchIndex>(indexMatches(before, L"find", cancel));
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selected);
        POINT oldScroll{};
        SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&oldScroll);
        setFindResults(hits, hits->offsets.front());
        presentFind();
        CHARRANGE after{};
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&after);
        POINT newScroll{};
        SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&newScroll);
        require(selected.cpMin == after.cpMin && selected.cpMax == after.cpMax &&
                    oldScroll.x == newScroll.x && oldScroll.y == newScroll.y,
                "Find background formatting preserves editor selection and scroll");
        require(revision == oldRevision && SendMessageW(input, EM_GETMODIFY, 0, 0) == dirty &&
                    SendMessageW(input, EM_CANUNDO, 0, 0) == canUndo,
                "Find formatting preserves revision modified flag and undo availability");
        setFindResults(nullptr, UINT32_MAX);
        SendMessageW(input, EM_UNDO, 0, 0);
        captureText();
        require(cachedText == originalText,
                "undo after Find removes the typed character rather than formatting");
        SendMessageW(input, EM_REDO, 0, 0);
        captureText();
        require(cachedText == before, "redo after Find restores the typed character");
        setFindResults(hits, hits->offsets.front());
        SendMessageW(input, WM_CHAR, L'Y', 1);
        require(!searchResults && activeSearch == UINT32_MAX,
                "editing immediately invalidates Find highlights");
    }
    auto loadLarge = [&](size_t size) {
        std::wstring large;
        while (large.size() < size)
            large += L"A short Markdown line for native editing.\n";
        updating = true;
        SETTEXTEX set{ST_DEFAULT, 1200};
        SendMessageW(input, EM_SETTEXTEX, (WPARAM)&set, (LPARAM)large.c_str());
        updating = false;
        textCurrent = false;
        fullCapture = true;
        captureText();
        baselineText = cachedText;
        title();
    };
    auto previewLarge = [&] {
        ++revision;
        checkedRevision = UINT64_MAX;
        POINT before{0, 300};
        SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&before);
        SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&before);
        check(true);
        deadline = GetTickCount64() + 10000;
        while (!preview && GetTickCount64() < deadline) {
            poll();
            Sleep(1);
        }
        require(preview, "large draft preview completes");
        position(78);
        togglePreview();
        position(78);
        POINT after{};
        SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&after);
        require(after.y == before.y, "source scroll survives preview resizing");
    };
    for (size_t size : {1024u * 1024u, 10u * 1024u * 1024u}) {
        loadLarge(size);
        if (size == 1024u * 1024u)
            previewLarge();
        CHARRANGE at{0, 0};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&at);
        auto began = std::chrono::steady_clock::now();
        SendMessageW(input, WM_CHAR, L'X', 1);
        double milliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        require(!textCurrent, "typing defers full draft capture");
        require(!fullCapture, "ordinary typing keeps a bounded capture range");
        require(milliseconds < 500, "large draft typing responsiveness");
        auto capturedAt = std::chrono::steady_clock::now();
        captureText();
        double captureMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - capturedAt).count();
        require(cachedText.starts_with(L"XA short"), "large draft typed character");
        std::cout << "editor_typing_" << size << "_units_ms=" << milliseconds << '\n';
        std::cout << "editor_capture_" << size << "_units_ms=" << captureMs << '\n';
    }
    // Keep file I/O and saved-preview state outside the timed typing cases.
    {
        filePath = testFolder / L"reuse.md";
        loadLarge(1024u * 1024u);
        previewLarge();
        auto activeDocument = rendered;
        auto heldText = findTextSnapshot();
        require(heldText == rendered->sourceBuffer && *heldText == cachedText,
                "search and statistics share the normalized preview snapshot");
        auto saveStarted = std::chrono::steady_clock::now();
        require(save(false) && job && job->reusePreview, "Save reuses current preview");
        while (saving && GetTickCount64() < deadline) {
            poll();
            Sleep(1);
        }
        double saveMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - saveStarted).count();
        require(!saving && activeDocument == rendered && baseline->exists &&
                    rendered->source().find(L"\r\n") != std::wstring::npos && *heldText == cachedText &&
                    *heldText != rendered->source() &&
                    rendered->source() == decode(readBaseline(filePath).bytes),
                "saving never invalidates an in-flight normalized text snapshot");
        std::cout << "editor_cached_save_1048576_units_ms=" << saveMs << '\n';
    }
    // A completion from a previous revision cannot replace current diagnostics or preview.
    if (job)
        job->cancel.store(true);
    if (validationJob)
        validationJob->cancel.store(true);
    auto stale = std::make_shared<Job>();
    stale->revision = revision - 1;
    stale->done = true;
    job = stale;
    checkDue = false;
    previewPending = false;
    auto previous = rendered;
    poll();
    require(rendered == previous, "stale validation rejected");
}
