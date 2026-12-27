#include "editor.h"
#include "background.h"
#include "dialog-theme.h"
#include "picker.h"
#include "writing-stats.h"
#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <fstream>
#include <richedit.h>
#include <richole.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <thread>
#include <tom.h>
#include <wincodec.h>
#include <windowsx.h>
#include <wrl/client.h>
#ifdef VMD_TESTING
#include <chrono>
#include <iostream>
#endif
#include <uxtheme.h>

namespace vm {
namespace {
// Present each small chrome surface only after its background and text are ready.
// Buffer the gutter/buttons rather than the Rich Edit document or preview.
class ChromePaint {
    HDC destination, memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    RECT bounds;

  public:
    ChromePaint(HDC dc, RECT rect) : destination(dc), bounds(rect) {
        if (rect.right <= rect.left || rect.bottom <= rect.top)
            return;
        memory = CreateCompatibleDC(dc);
        bitmap = CreateCompatibleBitmap(dc, rect.right - rect.left, rect.bottom - rect.top);
        if (memory && bitmap) {
            previous = SelectObject(memory, bitmap);
            SetViewportOrgEx(memory, -rect.left, -rect.top, nullptr);
        }
    }
    HDC dc() const {
        return previous ? memory : destination;
    }
    ~ChromePaint() {
        if (previous) {
            BitBlt(destination, bounds.left, bounds.top, bounds.right - bounds.left,
                   bounds.bottom - bounds.top, memory, bounds.left, bounds.top, SRCCOPY);
            SelectObject(memory, previous);
        }
        if (bitmap)
            DeleteObject(bitmap);
        if (memory)
            DeleteDC(memory);
    }
};
std::optional<CHARRANGE> sourceParagraph(HWND input, LONG at) {
    Microsoft::WRL::ComPtr<IRichEditOle> ole;
    SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
    Microsoft::WRL::ComPtr<ITextDocument> document;
    Microsoft::WRL::ComPtr<ITextRange> range;
    if (!ole || FAILED(ole.As(&document)) || FAILED(document->Range(at, at, &range)) ||
        FAILED(range->Expand(tomParagraph, nullptr)))
        return {};
    CHARRANGE result{};
    if (FAILED(range->GetStart(&result.cpMin)) || FAILED(range->GetEnd(&result.cpMax)))
        return {};
    // TOM includes the paragraph mark, including the final implicit mark.
    result.cpMax = std::max(result.cpMin, result.cpMax - 1);
    return result;
}
constexpr unsigned Save = 1, Preview = 2, Finish = 3, Heading = 4, BoldAction = 5, ItalicAction = 6, Link = 7,
                   MoreInsert = 8, Warnings = 9, Overflow = 10, UnderlineAction = 11, Live = 12, Code = 13,
                   List = 14, ImageAction = 15, Recover = 16, Source = 17;
constexpr size_t toolbarOrder[] = {0, 15, 16, 11, 1, 2, 3, 4, 5, 10, 6, 12, 13, 14, 7, 8};
const wchar_t *labels[] = {L"Save", L"Preview", L"Read",     L"Heading",  L"Bold",      L"Italic",
                           L"Link", L"Insert",  L"Warnings", L"More…",    L"Underline", L"Split",
                           L"Code", L"List",    L"Image",    L"Recover…", L"Source"};
const wchar_t *tips[] = {L"Save (Ctrl+S)",
                         L"Toggle source / preview (Ctrl+Shift+V)",
                         L"Return to the read-only document",
                         L"Heading level (Ctrl+Shift+1–6; Ctrl+Shift+0 for normal text)",
                         L"Bold (Ctrl+B)",
                         L"Italic (Ctrl+I)",
                         L"Insert link (Ctrl+K)",
                         L"Insert Markdown",
                         L"Show validation warnings",
                         L"More editing actions",
                         L"Underline (Ctrl+U)",
                         L"Split source and live preview (Ctrl+Shift+L)",
                         L"Insert fenced code block (Ctrl+Shift+C)",
                         L"Bulleted, numbered, or task list",
                         L"Insert image (Ctrl+Shift+I)",
                         L"Recover a draft from a previous session (Ctrl+Shift+R)",
                         L"Show only the Markdown source"};
std::wstring windowText(HWND window) {
    int count = GetWindowTextLengthW(window);
    std::wstring result((size_t)count + 1, L'\0');
    GetWindowTextW(window, result.data(), count + 1);
    result.resize(count);
    return result;
}
struct Fields {
    std::wstring title, firstLabel, secondLabel, first, second;
    bool numbers = false, browse = false, dark = false;
    HBRUSH brush = nullptr;
    HBRUSH inputBrush = nullptr;
};
INT_PTR CALLBACK fieldProc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
    auto fields = (Fields *)GetWindowLongPtrW(dialog, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        fields = (Fields *)lp;
        SetWindowLongPtrW(dialog, DWLP_USER, lp);
        SetPropW(dialog, L"VolturaFieldDialog", (HANDLE)1);
        SetWindowTextW(dialog, fields->title.c_str());
        SetDlgItemTextW(dialog, 101, fields->firstLabel.c_str());
        SetDlgItemTextW(dialog, 102, fields->secondLabel.c_str());
        SetDlgItemTextW(dialog, 201, fields->first.c_str());
        SetDlgItemTextW(dialog, 202, fields->second.c_str());
        ShowWindow(GetDlgItem(dialog, 203), fields->browse ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(dialog, 204), fields->browse ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(dialog, 103), fields->numbers ? SW_SHOW : SW_HIDE);
        BOOL dark = fields->dark;
        DwmSetWindowAttribute(dialog, 20, &dark, sizeof(dark));
        return TRUE;
    }
    if (!fields)
        return FALSE;
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) {
        SetTextColor((HDC)wp, nativeColors(fields->dark).text);
        bool input = msg == WM_CTLCOLOREDIT;
        SetBkColor((HDC)wp,
                   input ? (nativeColors(fields->dark).panel) : (nativeColors(fields->dark).background));
        return (INT_PTR)(input ? fields->inputBrush : fields->brush);
    }
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        PAINTSTRUCT paint{};
        HDC dc = msg == WM_PAINT ? BeginPaint(dialog, &paint) : (HDC)wp;
        int saved = SaveDC(dc);
        RECT client{};
        GetClientRect(dialog, &client);
        FillRect(dc, &client, fields->brush);
        int dpi = GetDpiForWindow(dialog);
        auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
        SelectObject(dc, GetStockObject(DC_PEN));
        SelectObject(dc, fields->inputBrush);
        for (int id : {201, 202}) {
            RECT rect{};
            GetWindowRect(GetDlgItem(dialog, id), &rect);
            MapWindowPoints(nullptr, dialog, (POINT *)&rect, 2);
            InflateRect(&rect, px(10), px(7));
            SetDCPenColor(dc, GetFocus() == GetDlgItem(dialog, id) ? (nativeColors(fields->dark).accent)
                                                                   : (nativeColors(fields->dark).border));
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, px(8), px(8));
        }
        RestoreDC(dc, saved);
        if (msg == WM_PAINT)
            EndPaint(dialog, &paint);
        return TRUE;
    }
    if (msg == WM_NOTIFY && ((NMHDR *)lp)->code == NM_CUSTOMDRAW) {
        auto draw = (NMCUSTOMDRAW *)lp;
        if (draw->dwDrawStage != CDDS_PREPAINT)
            return FALSE;
        auto dc = draw->hdc;
        int saved = SaveDC(dc);
        auto rect = draw->rc;
        FillRect(dc, &rect, fields->brush);
        bool primary = draw->hdr.idFrom == IDOK;
        bool pressed = (draw->uItemState & CDIS_SELECTED) != 0;
        bool hot = (draw->uItemState & CDIS_HOT) != 0;
        bool focus = (draw->uItemState & CDIS_FOCUS) != 0;
        auto &colors = nativeColors(fields->dark);
        auto fill = primary   ? (contrastMode ? GetSysColor(COLOR_HIGHLIGHT)
                                 : pressed    ? RGB(32, 78, 163)
                                 : hot        ? RGB(52, 111, 220)
                                              : RGB(39, 95, 199))
                    : pressed ? colors.pressed
                    : hot     ? colors.hover
                              : colors.panel;
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, fill);
        SetDCPenColor(dc, focus     ? (nativeColors(fields->dark).accent)
                          : primary ? fill
                                    : nativeColors(fields->dark).border);
        int radius = MulDiv(8, GetDpiForWindow(dialog), 96);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
        SelectObject(dc, (HFONT)SendMessageW(draw->hdr.hwndFrom, WM_GETFONT, 0, 0));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, primary ? (contrastMode ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(255, 255, 255))
                                 : colors.text);
        auto text = windowText(draw->hdr.hwndFrom);
        DrawTextW(dc, text.c_str(), (int)text.size(), &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (focus && !(SendMessageW(draw->hdr.hwndFrom, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
            InflateRect(&rect, -4, -4);
            DrawFocusRect(dc, &rect);
        }
        RestoreDC(dc, saved);
        SetWindowLongPtrW(dialog, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)
            InvalidateRect(dialog, nullptr, FALSE);
        if (LOWORD(wp) == 204 && fields->browse) {
            fields->first = windowText(GetDlgItem(dialog, 201));
            if (fields->first.empty())
                fields->first = L"Image description";
            fields->second = L"path/to/image.png";
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        if (LOWORD(wp) == 203) {
            wchar_t path[32768]{};
            OPENFILENAMEW chooser{sizeof(chooser)};
            chooser.hwndOwner = dialog;
            chooser.lpstrFile = path;
            chooser.nMaxFile = 32768;
            chooser.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.gif;*.svg\0All files\0*.*\0";
            chooser.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&chooser))
                SetDlgItemTextW(dialog, 202, path);
            return TRUE;
        }
        if (LOWORD(wp) == IDOK) {
            auto first = windowText(GetDlgItem(dialog, 201)), second = windowText(GetDlgItem(dialog, 202));
            if (fields->numbers) {
                auto valid = [](const std::wstring &s, unsigned limit) {
                    return !s.empty() && s.size() <= 3 && s.find_first_not_of(L"0123456789") == s.npos &&
                           std::stoul(s) >= 1 && std::stoul(s) <= limit;
                };
                if (!valid(first, 100) || !valid(second, 256)) {
                    themedMessageBox(dialog, L"Choose 1–100 body rows and 1–256 columns.", L"Insert table",
                                     MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
            } else if (second.empty() || second.find_first_of(L"\r\n") != second.npos ||
                       first.find_first_of(L"\r\n") != first.npos) {
                themedMessageBox(dialog, L"Enter a destination and keep each field on one line.",
                                 fields->title.c_str(), MB_OK | MB_ICONINFORMATION);
                return TRUE;
            }
            fields->first = std::move(first);
            fields->second = std::move(second);
            EndDialog(dialog, IDOK);
            return TRUE;
        }
    }
    return FALSE;
}
bool prompt(HWND owner, Fields &fields) {
    // In-memory resource keeps the portable executable independent of external UI files.
    std::vector<WORD> words;
    auto word = [&](WORD value) { words.push_back(value); };
    auto dword = [&](DWORD value) {
        word((WORD)value);
        word((WORD)(value >> 16));
    };
    auto string = [&](const wchar_t *text) {
        do {
            word(*text);
        } while (*text++);
    };
    dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | DS_MODALFRAME | DS_SETFONT | DS_CENTER);
    dword(0);
    word(9);
    word(0);
    word(0);
    word(300);
    word(162);
    word(0);
    word(0);
    string(L"");
    word(9);
    string(L"Segoe UI");
    auto control = [&](DWORD style, short x, short y, short width, short height, WORD id, WORD type,
                       const wchar_t *text) {
        if (words.size() % 2)
            word(0);
        dword(WS_CHILD | WS_VISIBLE | style);
        dword(0);
        word(x);
        word(y);
        word(width);
        word(height);
        word(id);
        word(0xffff);
        word(type);
        string(text);
        word(0);
    };
    control(0, 16, 12, 268, 12, 101, 0x82, L"");
    control(WS_TABSTOP | ES_AUTOHSCROLL, 21, 31, 258, 12, 201, 0x81, L"");
    control(0, 16, 56, 268, 12, 102, 0x82, L"");
    control(WS_TABSTOP | ES_AUTOHSCROLL, 21, 75, 258, 12, 202, 0x81, L"");
    control(WS_TABSTOP | BS_PUSHBUTTON, 16, 100, 65, 22, 203, 0x80, L"Browse…");
    control(WS_TABSTOP | BS_PUSHBUTTON, 88, 100, 76, 22, 204, 0x80, L"Placeholder");
    control(WS_TABSTOP | BS_DEFPUSHBUTTON, 148, 128, 64, 22, IDOK, 0x80, L"Insert");
    control(WS_TABSTOP | BS_PUSHBUTTON, 220, 128, 64, 22, IDCANCEL, 0x80, L"Cancel");
    // The last static supplies screen readers with the selected row-count convention.
    control(0, 16, 101, 268, 16, 103, 0x82, fields.numbers ? L"A header row is added automatically." : L"");
    fields.brush = CreateSolidBrush(nativeColors(fields.dark).background);
    fields.inputBrush = CreateSolidBrush(nativeColors(fields.dark).panel);
    DialogThemeScope theme;
    auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), (DLGTEMPLATE *)words.data(), owner,
                                          fieldProc, (LPARAM)&fields);
    DeleteObject(fields.brush);
    DeleteObject(fields.inputBrush);
    return result == IDOK;
}
} // namespace
struct Editor::Job : DraftModel {
    enum Kind { Initialize, Validate, Write } kind = Validate;
    std::atomic_bool done = false, cancel = false;
    uint64_t revision = 0;
    std::vector<Diagnostic> diagnostics;
    FileBaseline baseline;
    SaveResult saved;
    bool reusePreview = false;
    std::optional<FileBaseline> approved;
    std::wstring error;
};
struct Editor::Auxiliary : DraftModel {
    enum Kind { Image, Export, Reload, Recover, Restore, ReplaceAll, Statistics } kind;
    std::atomic_bool done = false, cancel = false;
    uint64_t revision = 0;
    std::filesystem::path path;
    std::wstring error;
    std::wstring text;
    bool changed = false, print = false;
    FileBaseline baseline;
    FileStamp stamp;
    std::vector<DraftRecovery::Draft> drafts;
    std::mutex printerMutex;
    HDC printer = nullptr;
    ~Auxiliary() {
        if (printer)
            DeleteDC(printer);
        if (kind == Image && cancel && !path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
};
Editor::Editor(HWND parent, const Document &document, bool isDark, unsigned scale, bool newFile)
    : owner(parent), filePath(document.path) {
    try {
        dark = isDark;
        dpi = scale;
        if (document.source().find(L'\0') != document.source().npos)
            throw std::runtime_error("This document contains null characters and cannot be edited safely. It "
                                     "remains available in reading mode.");
        richEdit = LoadLibraryW(L"Msftedit.dll");
        if (!richEdit)
            throw std::runtime_error("Windows could not load its text editor.");
        WNDCLASSW cls{};
        cls.lpfnWndProc = windowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"VolturaMarkdownEditor";
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassW(&cls);
        panel = CreateWindowExW(0, cls.lpszClassName, L"Markdown editor",
                                WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 1, 1, owner, nullptr,
                                cls.hInstance, this);
        input =
            CreateWindowExW(0, MSFTEDIT_CLASS, L"Markdown source",
                            WS_CHILD | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
                                ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN | ES_DISABLENOSCROLL,
                            0, 0, 1, 1, panel, (HMENU)100, cls.hInstance, nullptr);
        if (!panel || !input)
            throw std::runtime_error("Windows could not create the text editor.");
        SendMessageW(input, EM_SETTEXTMODE, TM_RICHTEXT | TM_MULTILEVELUNDO, 0);
        SendMessageW(input, EM_EXLIMITTEXT, 0, 500000000);
        SendMessageW(input, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SCROLL);
        RevokeDragDrop(input);
        DragAcceptFiles(input, TRUE);
        SetWindowSubclass(input, inputProc, 1, (DWORD_PTR)this);
        // Native scrollbar areas are outside the visible region. The parent
        // owns the themed tracks; Rich Edit supplies only scroll state.
        SetWindowRgn(input, CreateRectRgn(0, 0, 0, 0), FALSE);
        SetWindowTheme(input, L"", L"");
        tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP, 0, 0, 0,
                                  0, panel, nullptr, cls.hInstance, nullptr);
        // Create controls in visual order so Tab traversal follows the toolbar.
        for (size_t pos = 0; pos <= std::size(toolbarOrder); ++pos) {
            auto i = pos == std::size(toolbarOrder) ? (size_t)Overflow - 1 : toolbarOrder[pos];
            buttons[i] =
                CreateWindowW(L"BUTTON", labels[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0,
                              1, 1, panel, (HMENU)(i + 1), cls.hInstance, nullptr);
            SetWindowSubclass(buttons[i], inputProc, 1, (DWORD_PTR)this);
            TOOLINFOW info{sizeof(info)};
            info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            info.hwnd = panel;
            info.uId = (UINT_PTR)buttons[i];
            info.lpszText = const_cast<wchar_t *>(tips[i]);
            SendMessageW(tooltip, TTM_ADDTOOLW, 0, (LPARAM)&info);
        }
        warningList = CreateWindowExW(0, L"LISTBOX", L"Markdown validation warnings",
                                      WS_CHILD | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT |
                                          LBS_DISABLENOSCROLL,
                                      0, 0, 1, 1, panel, (HMENU)101, cls.hInstance, nullptr);
        SetWindowSubclass(warningList, inputProc, 1, (DWORD_PTR)this);
        SetWindowRgn(warningList, CreateRectRgn(0, 0, 0, 0), FALSE);
        SetWindowTheme(warningList, L"", L"");
        cachedText = baselineText = editText(document.source());
        resetCapture();
        setSourceText(cachedText);
        theme(isDark, scale);
        RECT client{};
        GetClientRect(owner, &client);
        live = client.right >= MulDiv(1000, dpi, 96);
        refreshModes();
        SetTimer(panel, 1, 40, nullptr);
        SetTimer(panel, 6, 600, nullptr);
        findMessage = RegisterWindowMessageW(FINDMSGSTRINGW);
        needsFirstSave = newFile && !filePath.empty();
        if (filePath.empty() || newFile) {
            ready = true;
            check();
        } else {
            SendMessageW(input, EM_SETREADONLY, TRUE, 0);
            job = std::make_shared<Job>();
            job->kind = Job::Initialize;
            auto result = job;
            auto path = filePath;
            auto expected = baselineText;
            startJob(result, [result, path, expected = std::move(expected)] {
                result->baseline = readBaseline(path);
                if (!result->baseline.exists || editText(decode(result->baseline.bytes)) != expected)
                    result->error = L"The file changed since it was opened. Reload it before editing.";
            });
        }
        title();
    } catch (...) {
        if (panel)
            DestroyWindow(panel);
        releaseStyles();
        if (font)
            DeleteObject(font);
        if (mono)
            DeleteObject(mono);
        if (background)
            DeleteObject(background);
        if (richEdit)
            FreeLibrary(richEdit);
        throw;
    }
}
Editor::~Editor() {
    if (!recoveredSnapshot.empty()) {
        std::error_code ec;
        std::filesystem::remove(recoveredSnapshot, ec);
    }
    if (findDialog)
        DestroyWindow(findDialog);
    if (recovery) {
        recovery->clear(true);
    }
    for (auto &weak : retiredRecovery)
        if (auto state = weak.lock())
            state->clear(true);
    if (auxiliary) {
        auxiliary->cancel = true;
    }
    if (job)
        job->cancel.store(true);
    if (validationJob)
        validationJob->cancel.store(true);
    if (panel)
        DestroyWindow(panel);
    releaseStyles();
    if (font)
        DeleteObject(font);
    if (mono)
        DeleteObject(mono);
    if (background)
        DeleteObject(background);
    if (richEdit)
        FreeLibrary(richEdit);
}
void Editor::releaseStyles() {
    for (auto &style : styleFonts)
        if (style)
            DeleteObject(std::exchange(style, nullptr));
}
void Editor::theme(bool isDark, unsigned scale) {
    releaseStyles();
    bool previousUpdating = updating;
    updating = true;
    Microsoft::WRL::ComPtr<IRichEditOle> ole;
    SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
    Microsoft::WRL::ComPtr<ITextDocument> tom;
    if (ole)
        ole.As(&tom);
    if (tom)
        tom->Undo(tomSuspend, nullptr);
    dark = isDark;
    dpi = scale;
    auto previousFont = font, previousMono = mono;
    font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, L"Segoe UI");
    mono = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    for (auto button : buttons) {
        SendMessageW(button, WM_SETFONT, (WPARAM)font, TRUE);
        SetWindowTheme(button, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
    SendMessageW(warningList, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(input, WM_SETFONT, (WPARAM)mono, TRUE);
    SendMessageW(input, EM_SETBKGNDCOLOR, 0, nativeColors(dark).background);
    CHARFORMAT2W format{sizeof(format)};
    format.dwMask = CFM_COLOR | CFM_BACKCOLOR;
    format.crBackColor = nativeColors(dark).background;
    format.crTextColor = nativeColors(dark).text;
    SendMessageW(input, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&format);
    if (previousFont)
        DeleteObject(previousFont);
    if (previousMono)
        DeleteObject(previousMono);
    if (background)
        DeleteObject(background);
    background = CreateSolidBrush(nativeColors(dark).background);
    dialogDark = dark;
    if (findDialog)
        themeDialog(findDialog, dark);
    layout();
    InvalidateRect(panel, nullptr, TRUE);
    updating = previousUpdating;
    if (tom)
        tom->Undo(tomResume, nullptr);
    SetTimer(panel, 5, 150, nullptr);
}
int Editor::headerHeight() const {
    return MulDiv(expanded ? 48 + warningRows * 21 : 42, dpi, 96);
}
int Editor::splitPosition(int width, int height) const {
    bool vertical = width >= MulDiv(1000, dpi, 96);
    int length = vertical ? width : std::max(1, height - headerHeight());
    int minimum = std::min(length / 2, MulDiv(vertical ? 240 : 120, dpi, 96));
    return (vertical ? 0 : headerHeight()) +
           std::clamp((int)(length * (vertical ? splitWidth : splitHeight)), minimum, length - minimum);
}
RECT Editor::splitBounds() const {
    RECT r{};
    if (!live || preview)
        return r;
    GetClientRect(panel, &r);
    int middle = splitPosition(r.right, r.bottom), half = MulDiv(4, dpi, 96);
    if (r.right >= MulDiv(1000, dpi, 96))
        return {middle - half, headerHeight(), middle + half, r.bottom};
    return {0, middle - half, r.right, middle + half};
}
RECT Editor::splitMargin() const {
    auto margin = splitBounds();
    if (IsRectEmpty(&margin))
        return margin;
    RECT source{}, panelBounds{};
    GetWindowRect(input, &source);
    MapWindowPoints(nullptr, panel, (POINT *)&source, 2);
    GetClientRect(panel, &panelBounds);
    if (panelBounds.right >= MulDiv(1000, dpi, 96))
        margin.left = std::min(margin.left, source.right);
    else
        margin.top = std::min(margin.top, source.bottom);
    return margin;
}
void Editor::paintSplit(HDC target) const {
    auto bounds = splitBounds();
    if (IsRectEmpty(&bounds))
        return;
    RECT panelBounds{};
    GetClientRect(panel, &panelBounds);
    bool vertical = panelBounds.right >= MulDiv(1000, dpi, 96);
    int thickness = std::max(1, MulDiv(1, dpi, 96));
    auto track = scrollTrack(input, vertical ? SB_VERT : SB_HORZ);
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE};
    SCROLLBARINFO state{sizeof(state)};
    bool unavailable = GetScrollBarInfo(input, vertical ? OBJID_VSCROLL : OBJID_HSCROLL, &state) &&
                       (state.rgstate[0] & STATE_SYSTEM_UNAVAILABLE);
    bool scrollbar = !unavailable && (vertical ? track.right > track.left : track.bottom > track.top) &&
                     GetScrollInfo(input, vertical ? SB_VERT : SB_HORZ, &info) &&
                     info.nMax - info.nMin + 1 > (int)info.nPage;
    std::array<int64_t, 7> key{bounds.left, bounds.top, bounds.right, bounds.bottom, dark, scrollbar, dpi};
    if (!target && paintedSplit == key)
        return;
    HDC destination = target ? target : GetDC(panel);
    if (!destination)
        return;
    {
        // The native scrollbar ends before the grip's hit area. Own the whole
        // intervening margin so no document pixels survive a move/no-erase paint.
        auto margin = splitMargin();
        ChromePaint buffered(destination, margin);
        auto dc = buffered.dc();
        FillRect(dc, &margin, background);
        int x = (bounds.left + bounds.right) / 2, y = (bounds.top + bounds.bottom) / 2;
        auto border = CreateSolidBrush(nativeColors(dark).border);
        if (!scrollbar) {
            RECT line = vertical ? RECT{x, bounds.top, x + thickness, bounds.bottom}
                                 : RECT{bounds.left, y, bounds.right, y + thickness};
            FillRect(dc, &line, border);
        }
        DeleteObject(border);
        auto grip = CreateSolidBrush(nativeColors(dark).muted);
        for (int i = -1; i <= 1; ++i) {
            int offset = MulDiv(i * 5, dpi, 96), size = std::max(2, MulDiv(2, dpi, 96));
            RECT dot = vertical ? RECT{x - size / 2, y + offset, x - size / 2 + size, y + offset + size}
                                : RECT{x + offset, y - size / 2, x + offset + size, y - size / 2 + size};
            FillRect(dc, &dot, grip);
        }
        DeleteObject(grip);
    }
    paintedSplit = key;
    if (!target)
        ReleaseDC(panel, destination);
}
RECT Editor::previewBounds(int top) const {
    RECT r;
    GetClientRect(owner, &r);
    r.top = top + headerHeight();
    if (live) {
        int gap = MulDiv(8, dpi, 96);
        if (r.right >= MulDiv(1000, dpi, 96))
            r.left = splitPosition(r.right, r.bottom - top) + gap / 2;
        else
            r.top = top + splitPosition(r.right, r.bottom - top) + gap / 2;
    }
    return r;
}
void Editor::position(int top) {
    RECT r;
    GetClientRect(owner, &r);
    RECT current;
    GetWindowRect(panel, &current);
    MapWindowPoints(nullptr, owner, (POINT *)&current, 2);
    RECT next{0, top, r.right, top + (preview ? headerHeight() : std::max(1L, r.bottom - top))};
    if (!EqualRect(&current, &next))
        MoveWindow(panel, next.left, next.top, next.right, next.bottom - next.top, TRUE);
    layout();
    if (!preview && restoreScroll) {
        SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&sourceScroll);
        restoreScroll = false;
    }
    if (!preview && revealSource) {
        revealSource = false;
        SendMessageW(input, EM_SCROLLCARET, 0, 0);
    }
}
void Editor::layout() {
    if (!input)
        return;
    RECT r;
    GetClientRect(panel, &r);
    auto px = [&](int n) { return MulDiv(n, dpi, 96); };
    // Preview refreshes also request layout. Keep unchanged controls visible and
    // in place so a content update cannot erase and repaint the whole toolbar.
    auto positionControl = [&](HWND control, int left, int top, int width, int height) {
        RECT current;
        GetWindowRect(control, &current);
        MapWindowPoints(nullptr, panel, (POINT *)&current, 2);
        RECT next{left, top, left + width, top + height};
        if (!EqualRect(&current, &next)) {
            bool scrollable = control == input || control == warningList;
            if (scrollable) {
                settingScrollRegion = true;
                SetWindowRgn(control, CreateRectRgn(0, 0, 0, 0), FALSE);
            }
            MoveWindow(control, left, top, width, height, TRUE);
            if (scrollable) {
                settingScrollRegion = false;
                updateScrollRegion(control);
            }
        }
    };
    int x = px(8), y = px(6), h = px(30), reserve = px(72);
    hiddenFrom = std::size(toolbarOrder);
    for (size_t order = 0; order < std::size(toolbarOrder); ++order) {
        size_t i = toolbarOrder[order];
        if (i == Recover - 1 && !recoveryAvailable) {
            ShowWindow(buttons[i], SW_HIDE);
            continue;
        }
        constexpr int widths[] = {52, 72, 50, 76, 32, 32, 46, 60, 106, 68, 32, 52, 50, 44, 58, 84, 66};
        int width = px(widths[i]);
        if (i == Source - 1 || i == Heading - 1 || i == Warnings - 1)
            x += px(6);
        if (x + width > r.right - reserve) {
            hiddenFrom = order;
            break;
        }
        positionControl(buttons[i], x, y, width, h);
        ShowWindow(buttons[i], SW_SHOWNA);
        x += width + px(4);
    }
    for (size_t order = hiddenFrom; order < std::size(toolbarOrder); ++order)
        ShowWindow(buttons[toolbarOrder[order]], SW_HIDE);
    ShowWindow(buttons[9], SW_SHOWNA);
    positionControl(buttons[9], std::min<LONG>(x, std::max(0L, r.right - reserve)), y, reserve - px(4), h);
    ShowWindow(warningList, expanded ? SW_SHOWNA : SW_HIDE);
    positionControl(warningList, px(8), px(42), std::max(1L, r.right - px(16)), px(warningRows * 21));
    int sourceWidth = std::max(1L, r.right - px(24));
    int sourceHeight = std::max(1L, r.bottom - headerHeight() - px(8));
    if (live) {
        if (r.right >= px(1000))
            sourceWidth = std::max(1, splitPosition(r.right, r.bottom) - px(20));
        else
            sourceHeight = std::max(1, splitPosition(r.right, r.bottom) - headerHeight() - px(8));
    }
    RECT sourceBounds{};
    GetWindowRect(input, &sourceBounds);
    MapWindowPoints(nullptr, panel, (POINT *)&sourceBounds, 2);
    // Reserve a stable gutter, with enough digits for even one-character lines.
    int gutter = px(12 + 8 * (int)std::max<size_t>(4, std::to_wstring(liveLength + 1).size()));
    sourceWidth = std::max(1, sourceWidth - gutter);
    RECT next{px(12) + gutter, headerHeight(), px(12) + gutter + sourceWidth, headerHeight() + sourceHeight};
    if (sourceWrapped != live) {
        // Wrap only the split source pane. Reflow is a view change, not an edit,
        // and must not run again on each live-preview refresh.
        LONG first = (LONG)SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0);
        LONG anchor = (LONG)SendMessageW(input, EM_LINEINDEX, first, 0);
        bool previousSyncing = syncing;
        syncing = true;
        SendMessageW(input, EM_SETTARGETDEVICE, 0, live ? 0 : 1);
        sourceWrapped = live;
        LONG line = (LONG)SendMessageW(input, EM_EXLINEFROMCHAR, 0, anchor);
        SendMessageW(input, EM_LINESCROLL, 0, line - SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0));
        syncing = previousSyncing;
    }
    if (!EqualRect(&sourceBounds, &next)) {
        settingScrollRegion = true;
        SetWindowRgn(input, CreateRectRgn(0, 0, 0, 0), FALSE);
        MoveWindow(input, next.left, next.top, sourceWidth, sourceHeight, FALSE);
        settingScrollRegion = false;
        updateScrollRegion(input);
        RedrawWindow(input, nullptr, nullptr, RDW_INVALIDATE | RDW_NOFRAME);
    }
    ShowWindow(input, preview ? SW_HIDE : SW_SHOWNA);
    updateScrollRegion(input);
    updateScrollRegion(warningList);
    paintScrollbars(input);
    paintScrollbars(warningList);
}
void Editor::title(bool restore) {
    // The header can paint many times per revision. Resolve the saved-text
    // comparison on a capture or state transition, never during a paint.
    std::wstring next = filePath.empty() ? L"Untitled" : filePath.filename().wstring();
    if (modified())
        next += L" *";
    if (displayTitle == next && !restore)
        return;
    displayTitle = std::move(next);
    if (GetWindowLongPtrW(panel, GWL_STYLE) & WS_VISIBLE)
        SetWindowTextW(owner, (displayTitle + L" — Voltura Markdown").c_str());
}
bool Editor::modified() const {
    return needsFirstSave || !textCurrent || cachedText != baselineText;
}
bool Editor::busy() const {
    return saving || !ready ||
           (auxiliary && (auxiliary->kind == Auxiliary::Image || auxiliary->kind == Auxiliary::Export ||
                          auxiliary->kind == Auxiliary::ReplaceAll || auxiliary->kind == Auxiliary::Restore));
}
void Editor::changed() {
    if (updating)
        return;
    searchResults.reset();
    searchMarkerRows.clear();
    activeSearch = UINT32_MAX;
    clearFindHighlights();
    bool firstChange = std::exchange(textCurrent, false);
    if (!localMutation)
        fullCapture = true;
    checkDue = false;
    ++revision;
    dirtyFrom = std::min(dirtyFrom, changeFrom == SIZE_MAX ? 0 : changeFrom);
    if (job && job->kind == Job::Validate)
        job->cancel.store(true);
    if (validationJob)
        validationJob->cancel.store(true);
    SetTimer(panel, 2, 400, nullptr);
    if (!checkpointScheduled) {
        SetTimer(panel, 3, 2000, nullptr);
        checkpointScheduled = true;
    }
    SetTimer(panel, 5, 600, nullptr);
    if (firstChange) {
        if (windowText(buttons[8]) != L"Checking…")
            SetWindowTextW(buttons[8], L"Checking…");
        title();
    }
    SendMessageW(owner, EditorChanged, 0, 0);
}
static LRESULT sourceLength(HWND input) {
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    return SendMessageW(input, EM_GETTEXTLENGTHEX, (WPARAM)&length, 0);
}
void Editor::setSourceText(const std::wstring &text) {
    // At these boundaries input is LF-normalized and has the same number
    // of UTF-16 units as the CR-separated text inside Rich Edit.
    if (text.size() > (size_t)SendMessageW(input, EM_GETLIMITTEXT, 0, 0))
        throw std::runtime_error("This document exceeds the editor's size limit.");
    auto assign = [&](const std::wstring &value) {
        SETTEXTEX set{ST_DEFAULT, 1200};
        return SendMessageW(input, EM_SETTEXTEX, (WPARAM)&set, (LPARAM)value.c_str()) == 1 &&
               sourceLength(input) == (LRESULT)value.size();
    };
    updating = true;
    bool complete = assign(text);
    if (!complete && (&text == &cachedText || !assign(cachedText))) {
        // Keep the last complete snapshot available to Save As.
        SendMessageW(input, EM_SETREADONLY, TRUE, 0);
    }
    if (complete)
        SendMessageW(input, EM_EMPTYUNDOBUFFER, 0, 0);
    updating = false;
    if (!complete)
        throw std::runtime_error("Windows could not load the complete text into the editor.");
}
// Save As can rebase relative links. Keep it one undoable edit and confirm
// Windows accepted the entire new source before marking the draft clean.
bool Editor::applySavedSource(const std::wstring &text) {
    CHARRANGE selection;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selection);
    CHARRANGE all{0, -1};
    updating = true;
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&all);
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)text.c_str());
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    updating = false;
    // A refused replacement can leave the entire old draft selected. Its
    // length alone cannot distinguish paths like ../old/a and ../new/a.
    CHARRANGE inserted{};
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&inserted);
    const auto expected = (LONG)text.size();
    bool complete =
        inserted.cpMin == expected && inserted.cpMax == expected && sourceLength(input) == expected;
    if (!complete) {
        try {
            setSourceText(cachedText);
        } catch (const std::exception &) {
            // The complete draft is still cached and can be saved elsewhere.
            SendMessageW(input, EM_SETREADONLY, TRUE, 0);
        }
    }
    auto size = (LONG)(complete ? text.size() : cachedText.size());
    selection.cpMin = std::min(selection.cpMin, size);
    selection.cpMax = std::min(selection.cpMax, size);
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selection);
    return complete;
}
void Editor::captureText() {
    if (textCurrent)
        return;
    if (!fullCapture && keptPrefix + keptSuffix <= cachedText.size() &&
        keptPrefix + keptSuffix <= liveLength) {
        size_t end = liveLength - keptSuffix;
        std::wstring changed(end - keptPrefix + 1, L'\0');
        TEXTRANGEW range{{(LONG)keptPrefix, (LONG)end}, changed.data()};
        auto count = end == keptPrefix ? 0u : (size_t)SendMessageW(input, EM_GETTEXTRANGE, 0, (LPARAM)&range);
        if (count == end - keptPrefix) {
            changed.resize(count);
            std::replace(changed.begin(), changed.end(), L'\r', L'\n');
            cachedText.replace(keptPrefix, cachedText.size() - keptPrefix - keptSuffix, changed);
            textCurrent = true;
            resetCapture();
            title();
            return;
        }
    }
    const auto count = sourceLength(input);
    if (count < 0 || count > 500000000)
        throw std::runtime_error("Windows could not measure the document. Please try again.");
    std::wstring text((size_t)count + 2, L'\0');
    GETTEXTEX get{(DWORD)(text.size() * sizeof(wchar_t)), GT_DEFAULT, 1200, nullptr, nullptr};
    auto n = SendMessageW(input, EM_GETTEXTEX, (WPARAM)&get, (LPARAM)text.data());
    if (n != count)
        throw std::runtime_error("Windows returned incomplete editor text. Please retry before saving.");
    text.resize((size_t)n);
    std::replace(text.begin(), text.end(), L'\r', L'\n');
    cachedText = std::move(text);
    textCurrent = true;
    resetCapture();
    title();
}
void Editor::resetCapture() {
    liveLength = keptPrefix = keptSuffix = cachedText.size();
    fullCapture = false;
}
void Editor::trackCapture(size_t start, size_t oldEnd, size_t newEnd) {
    if (fullCapture)
        return;
    if (start > oldEnd || oldEnd > liveLength || newEnd < start) {
        fullCapture = true;
        return;
    }
    keptPrefix = std::min(keptPrefix, start);
    keptSuffix = std::min(keptSuffix, liveLength - oldEnd);
    liveLength = liveLength - (oldEnd - start) + (newEnd - start);
}
void Editor::check(bool forPreview) {
    if (!ready || saving)
        return;
    captureText();
    checkDue = true;
    previewPending = previewPending || forPreview;
    if (checkedRevision == revision && rendered) {
        checkDue = false;
        if (previewPending) {
            previewPending = false;
            SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&sourceScroll);
            preview = true;
            refreshModes();
            PostMessageW(owner, EditorPreview, 0, 0);
        } else if (live)
            PostMessageW(owner, EditorPreview, 0, 0);
        return;
    }
    if (job) {
        job->cancel.store(true);
        return;
    }
    checkDue = false;
    auto result = std::make_shared<Job>();
    result->revision = revision;
    job = result;
    auto source = cachedText;
    auto path = linkBase();
    startJob(result, [result, source = std::move(source), path]() mutable {
        static_cast<DraftModel &>(*result) = analyzeDraft(std::move(source), path, result->cancel);
    });
}
void Editor::updateWarnings() {
    // Keep the last size while validation is pending, then reserve only the
    // lines in use. A single warning should not displace five lines of prose.
    auto rows = (int)std::clamp<size_t>(diagnostics.size(), 1, 5);
    if (std::exchange(warningRows, rows) != rows && expanded)
        PostMessageW(owner, EditorLayout, 0, 0);
    auto total = diagnostics.size();
    if (total && diagnostics.back().omitted)
        total += diagnostics.back().omitted - 1;
    auto label = std::to_wstring(total) + (total == 1 ? L" warning" : L" warnings");
    SetWindowTextW(buttons[8], label.c_str());
    SendMessageW(warningList, LB_RESETCONTENT, 0, 0);
    for (auto &issue : diagnostics) {
        auto text =
            issue.omitted ? issue.message : L"Line " + std::to_wstring(issue.line) + L": " + issue.message;
        SendMessageW(warningList, LB_ADDSTRING, 0, (LPARAM)text.c_str());
    }
    if (diagnostics.empty())
        SendMessageW(warningList, LB_ADDSTRING, 0, (LPARAM)L"No Markdown warnings.");
}
void Editor::acceptAnalysis(DraftModel &model) {
    rendered = model.document;
    checkedRevision = outlineRevision = revision;
    headings = std::move(model.headings);
    fences = std::move(model.fences);
    dirtyFrom = SIZE_MAX;
    diagnostics.clear();
    if (validationJob) {
        validationJob->cancel = true;
        validationJob.reset();
    }
    if (!model.validate) {
        updateWarnings();
        return;
    }
    // Link and filesystem checks are advisory. A slow folder must never hold
    // up the formatted preview or delay durable completion of a save.
    auto result = std::make_shared<Job>();
    result->revision = revision;
    validationJob = result;
    SetWindowTextW(buttons[8], L"Checking…");
    SendMessageW(warningList, LB_RESETCONTENT, 0, 0);
    startJob(result, [result, verify = std::move(model.validate), document = rendered] {
        result->diagnostics = verify(*document, result->cancel);
    });
}
void Editor::poll() {
    if (validationJob && validationJob->done.load(std::memory_order_acquire)) {
        auto validation = std::move(validationJob);
        if (!validation->cancel && validation->revision == revision) {
            diagnostics = std::move(validation->diagnostics);
            updateWarnings();
            if (!validation->error.empty())
                SetWindowTextW(buttons[8], L"Check failed");
        }
    }
    if (!job || !job->done.load(std::memory_order_acquire))
        return;
    auto result = std::move(job);
    if (result->kind == Job::Initialize) {
        if (!result->error.empty()) {
            themedMessageBox(owner, result->error.c_str(), L"Edit Markdown", MB_OK | MB_ICONERROR);
            PostMessageW(owner, EditorFinish, 0, 0);
            return;
        }
        baseline = std::make_shared<FileBaseline>(std::move(result->baseline));
        ready = true;
        SendMessageW(input, EM_SETREADONLY, FALSE, 0);
        check();
        focus();
        return;
    }
    if (result->kind == Job::Validate) {
        if (result->revision == revision && !result->cancel.load()) {
            if (result->document)
                acceptAnalysis(*result);
            if (result->document && (live || preview))
                PostMessageW(owner, EditorPreview, preview ? 1 : 0, 0);
            if (!result->error.empty()) {
                SetWindowTextW(buttons[8], L"Check failed");
                previewPending = false;
            }
        }
        if (previewPending || checkDue)
            check(previewPending);
        return;
    }
    saving = false;
    EnableWindow(panel, TRUE);
    SendMessageW(input, EM_SETREADONLY, FALSE, 0);
    if (!result->error.empty())
        result->saved.error = result->error;
    switch (result->saved.status) {
    case SaveResult::Saved: {
        const auto &savedText = result->document->sourceBuffer;
        if (!result->reusePreview && *savedText != cachedText) {
            if (!applySavedSource(*savedText)) {
                needsFirstSave = true;
                title();
                PostMessageW(owner, EditorSaved, 1, 0);
                themedMessageBox(owner,
                                 L"The new file was saved, but Windows could not display all the rewritten "
                                 L"links. Your original draft is still open. Reopen the saved file to "
                                 L"continue working in the new location.",
                                 L"Save As", MB_OK | MB_ICONWARNING);
                break;
            }
            cachedText = *savedText;
            resetCapture();
            textCurrent = true;
            ++revision;
            checkedRevision = outlineRevision = revision;
        }
        if (!recoveredSnapshot.empty()) {
            std::error_code ignored;
            std::filesystem::remove(recoveredSnapshot, ignored);
            recoveredSnapshot.clear();
            discoverDrafts();
        }
        needsFirstSave = false;
        baseline = std::make_shared<FileBaseline>(std::move(result->saved.baseline));
        baselineText = cachedText;
        filePath = savePath;
        recoveredBase.clear();
        externalChanged = false;
        diskStamp = result->saved.stamp;
        retireRecovery();
        result->document->sourceBuffer = std::move(result->saved.sourceBuffer);
        result->document->encoding = std::move(result->saved.encoding);
        if (!result->reusePreview)
            acceptAnalysis(*result);
        title();
        PostMessageW(owner, EditorSaved, 0, 0);
        break;
    }
    case SaveResult::Conflict: {
        int choice =
            themedMessageBox(owner,
                             L"The destination changed outside Voltura Markdown.\n\nYes: overwrite the "
                             L"current file\nNo: Save As another file\nCancel: keep editing",
                             L"File changed", MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
        if (choice == IDYES)
            startSave(std::move(result->saved.baseline));
        else if (choice == IDNO) {
            if (!save(true))
                PostMessageW(owner, EditorSaved, 1, 0);
        } else
            PostMessageW(owner, EditorSaved, 1, 0);
        break;
    }
    case SaveResult::NeedsUtf8:
        if (themedMessageBox(owner, L"This encoding cannot represent your changes. Save as UTF-8 instead?",
                             L"Save Markdown", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            convertUtf8 = true;
            startSave(std::move(result->approved));
        } else
            PostMessageW(owner, EditorSaved, 1, 0);
        break;
    default:
        themedMessageBox(owner,
                         result->saved.error.empty()
                             ? L"The file could not be saved. Your draft is still open."
                             : result->saved.error.c_str(),
                         L"Save Markdown", MB_OK | MB_ICONERROR);
        PostMessageW(owner, EditorSaved, 1, 0);
        break;
    }
}
void Editor::startSave(std::optional<FileBaseline> approved, std::optional<SaveTarget> target) {
    if (auxiliary && auxiliary->kind == Auxiliary::Reload) {
        auxiliary->cancel = true;
        auxiliary.reset();
    }
    if (job)
        job->cancel.store(true);
    auto result = std::make_shared<Job>();
    result->kind = Job::Write;
    result->reusePreview =
        checkedRevision == revision && rendered && rendered->path == savePath && savePath == linkBase();
    if (result->reusePreview)
        result->document = rendered;
    result->approved = std::move(approved);
    auto snapshot = result->reusePreview ? findTextSnapshot() : nullptr;
    auto text = snapshot ? std::wstring() : cachedText;
    auto path = savePath;
    auto original = baseline;
    auto originalPath = linkBase();
    bool utf8 = convertUtf8;
    auto limit = (size_t)SendMessageW(input, EM_GETLIMITTEXT, 0, 0);
    job = result;
    saving = true;
    EnableWindow(panel, FALSE);
    SendMessageW(input, EM_SETREADONLY, TRUE, 0);
    startJob(result, [result, text = std::move(text), snapshot, path = std::move(path),
                      originalPath = std::move(originalPath), original = std::move(original),
                      target = std::move(target), utf8, limit]() mutable {
        try {
            if (target) {
                auto selected = readBaseline(path);
                if (!target->matches(selected.stamp)) {
                    result->saved.status = SaveResult::Conflict;
                    result->saved.baseline = std::move(selected);
                    return;
                }
                result->approved = std::move(selected);
            }
            if (!snapshot) {
                if (path != originalPath) {
                    text = rebaseLocalLinks(text, originalPath, path);
                    if (text.size() > limit)
                        throw std::runtime_error("Rewriting links would exceed the editor's size limit. "
                                                 "Choose a location closer to the original file.");
                }
                static_cast<DraftModel &>(*result) = analyzeDraft(std::move(text), path, result->cancel);
            }
            const auto &expected = result->approved ? *result->approved : *original;
            result->saved =
                saveDraft(path, snapshot ? *snapshot : result->document->source(), expected, *original, utf8);
        } catch (const std::exception &e) {
            result->saved.error = fromUtf8(e.what());
        }
    });
}
bool Editor::save(bool saveAs) {
    if (auxiliary && (auxiliary->kind == Auxiliary::Image || auxiliary->kind == Auxiliary::ReplaceAll ||
                      auxiliary->kind == Auxiliary::Restore)) {
        themedMessageBox(
            owner, L"An editing action is still running. Save again when its changes appear in the source.",
            L"Save Markdown", MB_OK);
        return false;
    }
    if (!ready || saving)
        return false;
    captureText();
    savePath = filePath;
    convertUtf8 = false;
    std::optional<SaveTarget> target;
    if (saveAs || filePath.empty()) {
        target = chooseSaveTarget(owner, filePath.empty() ? L"Untitled.md" : filePath, false);
        if (!target)
            return false;
        savePath = target->path;
        if (savePath == filePath)
            target.reset();
    }
    KillTimer(panel, 2);
    startSave({}, std::move(target));
    return true;
}
Editor::Leave Editor::leave() {
    if (auxiliary && auxiliary->kind == Auxiliary::Export) {
        themedMessageBox(owner,
                         L"The export or print job is still running. Finish this action after it completes.",
                         L"Edit Markdown", MB_OK);
        return Leave::Cancel;
    }
    if (auxiliary && (auxiliary->kind == Auxiliary::Image || auxiliary->kind == Auxiliary::ReplaceAll ||
                      auxiliary->kind == Auxiliary::Restore)) {
        themedMessageBox(
            owner,
            L"An editing action is still running. Finish this action when its changes appear in the source.",
            L"Edit Markdown", MB_OK);
        return Leave::Cancel;
    }
    if (saving)
        return Leave::Cancel;
    captureText();
    if (!modified())
        return Leave::Allow;
    int answer = themedMessageBox(owner, L"Save changes before leaving this draft?", L"Unsaved Markdown",
                                  MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer == IDNO)
        return Leave::Allow;
    if (answer == IDYES && save())
        return Leave::Saving;
    return Leave::Cancel;
}
void Editor::replace(const TextEdit &edit) {
    if (!ready || saving || preview)
        return;
    if (textCurrent && edit.length == edit.replacement.size() &&
        std::wstring_view(cachedText).substr(edit.start, edit.length) == edit.replacement) {
        focus();
        return;
    }
    if (edit.replacement.size() > edit.length) {
        auto length = fullCapture ? (size_t)sourceLength(input) : liveLength;
        auto limit = (size_t)SendMessageW(input, EM_GETLIMITTEXT, 0, 0);
        if (length > limit || edit.replacement.size() - edit.length > limit - length)
            throw std::runtime_error("This edit would exceed the document size limit.");
    }
    CHARRANGE range{(LONG)edit.start, (LONG)(edit.start + edit.length)};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&range);
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    changeFrom = edit.start;
    SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)edit.replacement.c_str());
    changeFrom = SIZE_MAX;
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    range.cpMin = (LONG)(edit.start + edit.selection);
    range.cpMax = range.cpMin + (LONG)edit.selected;
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&range);
    SendMessageW(input, EM_SCROLLCARET, 0, 0);
    focus();
}
void Editor::insert(Insert kind, unsigned level) {
    if (preview) {
        preview = false;
        refreshModes();
        PostMessageW(owner, EditorLayout, 0, 0);
    }
    if (!ready || saving)
        return;
    captureText();
    CHARRANGE range;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
    if (kind == Insert::Table) {
        Fields fields{
            L"Insert table", L"Body rows (1–100)", L"Columns (1–256)", L"3", L"2", true, false, dark};
        if (prompt(owner, fields))
            replace(insertMarkdown(cachedText, range.cpMin, range.cpMax, kind, std::stoul(fields.first),
                                   std::stoul(fields.second)));
    } else if (kind == Insert::Link || kind == Insert::Image) {
        Fields fields{kind == Insert::Image ? L"Insert image" : L"Insert link",
                      kind == Insert::Image ? L"Alt text" : L"Link text",
                      L"Destination (URL or file path)",
                      cachedText.substr(range.cpMin, range.cpMax - range.cpMin),
                      L"",
                      false,
                      kind == Insert::Image,
                      dark};
        if (!prompt(owner, fields))
            return;
        std::filesystem::path destination(fields.second);
        if (destination.is_absolute() && fields.second.find(L"://") == fields.second.npos) {
            if (!linkBase().empty()) {
                auto relative =
                    destination.lexically_relative(std::filesystem::absolute(linkBase()).parent_path());
                if (!relative.empty())
                    destination = relative;
            }
            fields.second = markdownFileDestination(destination);
        }
        replace(
            insertMarkdown(cachedText, range.cpMin, range.cpMax, kind, 0, 0, fields.first, fields.second));
    } else
        replace(insertMarkdown(cachedText, range.cpMin, range.cpMax, kind, level));
}
unsigned Editor::trackMenu(HMENU menu, UINT flags, int x, int y) {
    // Keep strings and item data alive throughout the native menu's modal loop.
    // Prepare only on opening a menu, never on startup or while typing.
    std::vector<std::wstring> rows(GetMenuItemCount(menu));
    for (UINT i = 0; i < rows.size(); ++i) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_FTYPE | MIIM_STRING;
        GetMenuItemInfoW(menu, i, TRUE, &item);
        rows[i].resize((size_t)item.cch + 1);
        item.dwTypeData = rows[i].data();
        ++item.cch;
        GetMenuItemInfoW(menu, i, TRUE, &item);
        rows[i].resize(item.cch);
        item.fMask = MIIM_FTYPE | MIIM_DATA;
        item.fType |= MFT_OWNERDRAW;
        item.dwItemData = (ULONG_PTR)&rows[i];
        SetMenuItemInfoW(menu, i, TRUE, &item);
    }
    auto brush = CreateSolidBrush(nativeColors(dark).panel);
    MENUINFO info{sizeof(info)};
    info.fMask = MIM_BACKGROUND | MIM_STYLE;
    info.hbrBack = brush;
    info.dwStyle = MNS_NOCHECK;
    SetMenuInfo(menu, &info);
    auto result = TrackPopupMenu(menu, flags | TPM_RETURNCMD, x, y, 0, panel, nullptr);
    // The caller destroys the menu; clear borrowed data before the rows go away.
    for (UINT i = 0; i < rows.size(); ++i) {
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_DATA;
        SetMenuItemInfoW(menu, i, TRUE, &item);
    }
    info.fMask = MIM_BACKGROUND;
    info.hbrBack = nullptr;
    SetMenuInfo(menu, &info);
    DeleteObject(brush);
    return result;
}
void Editor::measureMenu(MEASUREITEMSTRUCT &item) const {
    auto &text = *reinterpret_cast<const std::wstring *>(item.itemData);
    auto dc = GetDC(panel);
    auto previous = SelectObject(dc, font);
    auto tab = text.find(L'\t');
    SIZE label{}, shortcut{};
    GetTextExtentPoint32W(dc, text.c_str(), (int)(tab == text.npos ? text.size() : tab), &label);
    if (tab != text.npos)
        GetTextExtentPoint32W(dc, text.c_str() + tab + 1, (int)(text.size() - tab - 1), &shortcut);
    SelectObject(dc, previous);
    ReleaseDC(panel, dc);
    item.itemWidth = label.cx + MulDiv(56, dpi, 96);
    if (tab != text.npos)
        item.itemWidth += shortcut.cx + MulDiv(40, dpi, 96);
    // Empty strings are separators in the editor menus.
    item.itemHeight = MulDiv(text.empty() ? 10 : 34, dpi, 96);
}
void Editor::drawMenu(const DRAWITEMSTRUCT &item) const {
    auto &text = *reinterpret_cast<const std::wstring *>(item.itemData);
    auto px = [this](int value) { return MulDiv(value, dpi, 96); };
    auto dc = item.hDC;
    auto saved = SaveDC(dc);
    auto r = item.rcItem;
    SetDCBrushColor(dc, nativeColors(dark).panel);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    bool disabled = (item.itemState & (ODS_DISABLED | ODS_GRAYED)) != 0;
    if (text.empty()) {
        SetDCPenColor(dc, nativeColors(dark).border);
        MoveToEx(dc, r.left + px(12), (r.top + r.bottom) / 2, nullptr);
        LineTo(dc, r.right - px(12), (r.top + r.bottom) / 2);
    } else {
        if ((item.itemState & ODS_SELECTED) && !disabled) {
            SelectObject(dc, GetStockObject(NULL_PEN));
            SetDCBrushColor(dc, nativeColors(dark).hover);
            RoundRect(dc, r.left + px(4), r.top + px(2), r.right - px(4), r.bottom - px(2), px(8), px(8));
            SelectObject(dc, GetStockObject(DC_PEN));
        }
        SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, disabled ? (nativeColors(dark).disabled) : (nativeColors(dark).text));
        auto label = r;
        label.left += px(34);
        label.right -= px(16);
        auto tab = text.find(L'\t');
        if (tab != text.npos) {
            auto shortcut = text.c_str() + tab + 1;
            int length = (int)(text.size() - tab - 1);
            SIZE size{};
            GetTextExtentPoint32W(dc, shortcut, length, &size);
            RECT cap{label.right - size.cx - px(16), (r.top + r.bottom - size.cy) / 2 - px(2), label.right,
                     (r.top + r.bottom + size.cy) / 2 + px(2)};
            SetDCBrushColor(dc, nativeColors(dark).keycap);
            SetDCPenColor(dc, nativeColors(dark).keyBorder);
            RoundRect(dc, cap.left, cap.top, cap.right, cap.bottom, px(6), px(6));
            DrawTextW(dc, shortcut, length, &cap, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
            label.right = cap.left - px(24);
        }
        DrawTextW(dc, text.c_str(), (int)(tab == text.npos ? text.size() : tab), &label,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        if (item.itemState & ODS_CHECKED) {
            auto pen = CreatePen(PS_SOLID, std::max(1, px(2)), nativeColors(dark).accent);
            auto previous = SelectObject(dc, pen);
            LONG x = r.left + px(14), y = (r.top + r.bottom) / 2;
            POINT points[] = {{x, y}, {x + px(3), y + px(3)}, {x + px(9), y - px(4)}};
            Polyline(dc, points, 3);
            SelectObject(dc, previous);
            DeleteObject(pen);
        }
    }
    RestoreDC(dc, saved);
}
void Editor::popup(bool overflow) {
    HMENU menu = CreatePopupMenu();
    if (overflow) {
        for (size_t order = hiddenFrom; order < std::size(toolbarOrder); ++order) {
            auto i = toolbarOrder[order];
            if (i + 1 == Recover)
                continue;
            bool checked = (i + 1 == Live && live) || (i + 1 == Preview && preview) ||
                           (i + 1 == Source && !preview && !live);
            AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : 0), i + 1, labels[i]);
        }
        if (hiddenFrom < std::size(toolbarOrder))
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 20, L"Save As…\tCtrl+Shift+S");
        AppendMenuW(menu, MF_STRING, 59, L"Export HTML…");
        AppendMenuW(menu, MF_STRING, 60, L"Print / PDF…");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 50, L"Find…\tCtrl+F");
        AppendMenuW(menu, MF_STRING, 51, L"Find and replace…\tCtrl+H");
        AppendMenuW(menu, MF_STRING, 52, L"Document outline…\tCtrl+Shift+O");
        AppendMenuW(menu, MF_STRING | (auxiliary ? MF_GRAYED : 0), 64, L"Document statistics…\tCtrl+Shift+D");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (SendMessageW(input, EM_CANUNDO, 0, 0) ? 0 : MF_GRAYED), 24,
                    L"Undo\tCtrl+Z");
        AppendMenuW(menu, MF_STRING | (SendMessageW(input, EM_CANREDO, 0, 0) ? 0 : MF_GRAYED), 25,
                    L"Redo\tCtrl+Y");
        AppendMenuW(menu, MF_STRING | (highlighting ? MF_CHECKED : 0), 57, L"Source and code highlighting");
        AppendMenuW(menu, MF_STRING | (synchronized ? MF_CHECKED : 0), 58, L"Synchronize split scrolling");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (canReload() ? 0 : MF_GRAYED), 61,
                    externalChanged ? L"File changed — reload from disk…" : L"Reload from disk…");
        AppendMenuW(menu, MF_STRING, 53, L"Recover draft…\tCtrl+Shift+R");
        if (auxiliary)
            AppendMenuW(menu, MF_STRING, 63, L"Cancel pending action");
    } else {
        const wchar_t *items[] = {L"Table…",
                                  L"Image…",
                                  L"Bulleted list\tCtrl+Shift+8",
                                  L"Numbered list\tCtrl+Shift+7",
                                  L"Task list\tCtrl+Shift+9",
                                  L"Quote\tCtrl+Shift+Q",
                                  L"Code block\tCtrl+Shift+C",
                                  L"Horizontal rule",
                                  L"Strikethrough\tCtrl+Shift+X",
                                  L"Inline code\tCtrl+Shift+K"};
        for (unsigned i = 0; i < std::size(items); ++i)
            AppendMenuW(menu, MF_STRING, 30 + i, items[i]);
        AppendMenuW(menu, MF_STRING, 62, L"Link to heading…");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 56, L"Edit table at caret…");
        AppendMenuW(menu, MF_STRING, 54, L"Copy image into assets folder…");
        AppendMenuW(menu, MF_STRING, 55, L"Paste image from clipboard");
    }
    auto button = buttons[overflow || !IsWindowVisible(buttons[7]) ? 9 : 7];
    RECT r;
    GetWindowRect(button, &r);
    unsigned action = trackMenu(menu, TPM_LEFTALIGN, r.left, r.bottom);
    DestroyMenu(menu);
    if (action)
        command(action);
}
void Editor::command(unsigned id) {
    if (saving)
        return;
    if (id >= 50 && id <= 64) {
        switch (id) {
        case 50:
            findReplace(false);
            break;
        case 51:
            findReplace(true);
            break;
        case 64: {
            if (auxiliary || !ready)
                break;
            auto source = findTextSnapshot();
            CHARRANGE range{};
            SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
            auto result = std::make_shared<Auxiliary>();
            result->kind = Auxiliary::Statistics;
            result->revision = revision;
            auxiliary = result;
            startJob(result, [result, source, range, original = baseline] {
                result->text = writingSummary(*source, range.cpMin, range.cpMax, *original, result->cancel);
            });
            break;
        }
        case 52:
            outline();
            break;
        case 53:
            recover();
            break;
        case 54: {
            wchar_t path[32768]{};
            OPENFILENAMEW dialog{sizeof(dialog)};
            dialog.hwndOwner = owner;
            dialog.lpstrFile = path;
            dialog.nMaxFile = 32768;
            dialog.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.gif;*.svg;*.bmp;*.webp\0All files\0*.*\0";
            dialog.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&dialog))
                addImage(path);
            break;
        }
        case 55:
            if (!pasteImage())
                themedMessageBox(owner, L"Copy an image or an image file first.", L"Paste image", MB_OK);
            break;
        case 56: {
            HMENU menu = CreatePopupMenu();
            const wchar_t *items[] = {L"Add row below",     L"Delete row",        L"Add column after",
                                      L"Delete column",     L"Align column left", L"Align column center",
                                      L"Align column right"};
            for (unsigned i = 0; i < std::size(items); ++i)
                AppendMenuW(menu, MF_STRING, i + 1, items[i]);
            POINT point;
            GetCursorPos(&point);
            auto action = trackMenu(menu, 0, point.x, point.y);
            DestroyMenu(menu);
            if (action)
                tableAction((TableAction)(action - 1));
            break;
        }
        case 57:
            highlighting = !highlighting;
            highlight();
            break;
        case 58:
            synchronized = !synchronized;
            break;
        case 59:
            exportDocument(false);
            break;
        case 60:
            exportDocument(true);
            break;
        case 61: {
            if (!canReload())
                break;
            captureText();
            if (modified() &&
                themedMessageBox(owner, L"Discard this draft and reload the file from disk?",
                                 L"Reload Markdown", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) != IDYES)
                break;
            auto result = std::make_shared<Auxiliary>();
            result->kind = Auxiliary::Reload;
            result->path = filePath;
            result->revision = revision;
            auxiliary = result;
            startJob(result, [result] {
                result->baseline = readBaseline(result->path);
                result->stamp = result->baseline.stamp;
                if (!result->baseline.exists)
                    throw std::runtime_error("The file no longer exists.");
                std::wstring encoding;
                auto source = decode(result->baseline.bytes, &encoding);
                if (source.find(L'\0') != source.npos)
                    throw std::runtime_error(
                        "This file contains null characters and cannot be edited safely.");
                static_cast<DraftModel &>(*result) =
                    analyzeDraft(editText(source), result->path, result->cancel);
                result->text = result->document->source();
                result->document->encoding = std::move(encoding);
                result->document->sourceBuffer = std::make_shared<const std::wstring>(std::move(source));
            });
            break;
        }
        case 62: {
            if (!rendered || checkedRevision != revision) {
                check();
                themedMessageBox(owner, L"The heading list is updating. Try again after validation finishes.",
                                 L"Link to heading", MB_OK);
                break;
            }
            auto document = rendered;
            std::vector<const Block *> choices;
            visitBlocks(document->blocks, [&](const Block &b) {
                if (b.kind == Kind::Heading && b.anchor)
                    choices.push_back(&b);
                return true;
            });
            if (choices.empty()) {
                themedMessageBox(owner, L"This document has no headings.", L"Link to heading", MB_OK);
                break;
            }
            auto selected = chooseItem(owner, L"Link to heading", L"Insert", choices.size(), [&](size_t i) {
                const auto &b = *choices[i];
                return PickerItem{std::wstring_view(document->text).substr(b.start, b.length), *b.anchor,
                                  b.level};
            });
            if (selected) {
                const auto &b = *choices[*selected];
                captureText();
                CHARRANGE r;
                SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&r);
                replace(insertMarkdown(cachedText, r.cpMin, r.cpMax, Insert::Link, 0, 0,
                                       std::wstring_view(document->text).substr(b.start, b.length),
                                       L"#" + *b.anchor));
            }
            break;
        }
        case 63:
            if (auxiliary) {
                auxiliary->cancel = true;
                std::lock_guard lock(auxiliary->printerMutex);
                if (auxiliary->printer)
                    CancelDC(auxiliary->printer);
            }
            break;
        }
        return;
    }
    if (id == Save)
        save();
    else if (id == Recover)
        recover();
    else if (id == Source) {
        previewPending = false;
        if (preview)
            togglePreview();
        else if (live)
            command(Live);
        else
            focus();
    } else if (id == Preview)
        togglePreview();
    else if (id == Finish)
        PostMessageW(owner, EditorFinish, 0, 0);
    else if (id == BoldAction)
        insert(Insert::Bold);
    else if (id == ItalicAction)
        insert(Insert::Italic);
    else if (id == UnderlineAction)
        insert(Insert::Underline);
    else if (id == Code)
        insert(Insert::Code);
    else if (id == ImageAction)
        insert(Insert::Image);
    else if (id == List) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 21, L"Bulleted list\tCtrl+Shift+8");
        AppendMenuW(menu, MF_STRING, 22, L"Numbered list\tCtrl+Shift+7");
        AppendMenuW(menu, MF_STRING, 23, L"Task list\tCtrl+Shift+9");
        RECT r;
        GetWindowRect(IsWindowVisible(buttons[13]) ? buttons[13] : buttons[9], &r);
        auto action = trackMenu(menu, 0, r.left, r.bottom);
        DestroyMenu(menu);
        if (action)
            command(action);
    } else if (id == Live) {
        live = !live;
        previewPending = false;
        if (preview) {
            preview = false;
            restoreScroll = true;
            refreshModes();
        }
        refreshModes();
        PostMessageW(owner, EditorLayout, 0, 0);
        if (live)
            check();
        focus();
    } else if (id == Link)
        insert(Insert::Link);
    else if (id == Heading) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 40, L"Normal text");
        for (unsigned i = 1; i <= 6; ++i)
            AppendMenuW(menu, MF_STRING, 40 + i, (L"Heading " + std::to_wstring(i)).c_str());
        RECT r;
        GetWindowRect(IsWindowVisible(buttons[3]) ? buttons[3] : buttons[9], &r);
        auto action = trackMenu(menu, 0, r.left, r.bottom);
        DestroyMenu(menu);
        if (action)
            insert(Insert::Heading, action - 40);
    } else if (id == MoreInsert || id == Overflow)
        popup(id == Overflow);
    else if (id == Warnings) {
        expanded = !expanded;
        InvalidateRect(buttons[8], nullptr, FALSE);
        PostMessageW(owner, EditorLayout, 0, 0);
    } else if (id == 20)
        save(true);
    else if (id >= 21 && id <= 23)
        insert(id == 21 ? Insert::Bullet : id == 22 ? Insert::Numbered : Insert::Task);
    else if (id == 24 || id == 25) {
        if (preview)
            togglePreview();
        SendMessageW(input, id == 24 ? EM_UNDO : EM_REDO, 0, 0);
        focus();
    } else if (id >= 30 && id <= 39) {
        const Insert kinds[] = {Insert::Table,  Insert::Image,     Insert::Bullet, Insert::Numbered,
                                Insert::Task,   Insert::Quote,     Insert::Code,   Insert::Rule,
                                Insert::Strike, Insert::InlineCode};
        insert(kinds[id - 30]);
    }
}
void Editor::refreshModes() {
    for (auto id : {Source, Live, Preview}) {
        auto button = buttons[id - 1];
        bool active = id == Source ? !preview && !live : id == Live ? live : preview;
        auto name = std::wstring(labels[id - 1]) + (active ? L" (active)" : L"");
        if (windowText(button) != name) {
            SetWindowTextW(button, name.c_str());
            InvalidateRect(button, nullptr, FALSE);
        }
    }
}
void Editor::togglePreview() {
    if (live) {
        live = false;
        refreshModes();
        PostMessageW(owner, EditorLayout, 0, 0);
    }
    if (preview) {
        preview = false;
        restoreScroll = true;
        refreshModes();
        PostMessageW(owner, EditorLayout, 0, 0);
        focus();
    } else
        check(true);
}
void Editor::focus() {
    if (!preview)
        SetFocus(input);
}
void Editor::setVisible(bool visible) {
    ShowWindow(panel, visible ? SW_SHOWNA : SW_HIDE);
    if (visible)
        title(true);
}
bool Editor::canReload() const {
    return ready && !saving && !auxiliary && !filePath.empty() && !needsFirstSave;
}
bool Editor::tab(bool backward, HWND noticeButton) {
    if (GetFocus() == input && GetKeyState(VK_CONTROL) >= 0) {
        if (!ready || saving || preview)
            return true;
        CHARRANGE range;
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
        if (range.cpMin == range.cpMax && !backward)
            return false;
        auto first = sourceParagraph(input, range.cpMin);
        auto last = sourceParagraph(input, range.cpMax > range.cpMin ? range.cpMax - 1 : range.cpMax);
        if (!first || !last)
            return true;
        LONG start = first->cpMin, end = last->cpMax;
        std::wstring text((size_t)(end - start) + 1, L'\0');
        TEXTRANGEW get{{start, end}, text.data()};
        text.resize((size_t)SendMessageW(input, EM_GETTEXTRANGE, 0, (LPARAM)&get));
        text = editText(text);
        auto edit = indentMarkdown(text, 0, text.size(), backward);
        if (range.cpMin == range.cpMax) {
            auto removed = text.size() - edit.replacement.size();
            auto caret = (size_t)(range.cpMin - start);
            edit.selection = caret > removed ? caret - removed : 0;
            edit.selected = 0;
        }
        edit.start += start;
        replace(edit);
        return true;
    }
    auto focusWindow = GetFocus();
    auto next = GetNextDlgTabItem(panel, IsChild(panel, focusWindow) ? focusWindow : nullptr, backward);
    if (noticeButton && next == GetNextDlgTabItem(panel, nullptr, backward))
        next = noticeButton;
    if (next)
        SetFocus(next);
    return true;
}
void Editor::find() {
    SendMessageW(owner, EditorFind, 0, 0);
}
void Editor::prepareFind() {
    if (preview)
        togglePreview();
    if (findDialog)
        DestroyWindow(findDialog);
}
std::shared_ptr<const std::wstring> Editor::findTextSnapshot() {
    captureText();
    if (checkedRevision == revision && rendered && rendered->source() == cachedText)
        return rendered->sourceBuffer;
    return std::make_shared<const std::wstring>(cachedText);
}
void Editor::setReplaceFind(const std::wstring &query, SearchOptions options) {
    wcsncpy_s(findBuffer.data(), findBuffer.size(), query.c_str(), _TRUNCATE);
    replaceFindFlags =
        FR_DOWN | (options.matchCase ? FR_MATCHCASE : 0) | (options.wholeWord ? FR_WHOLEWORD : 0);
}
void Editor::setFindResults(std::shared_ptr<const MatchIndex> results, uint32_t active) {
    clearFindHighlights();
    searchResults = std::move(results);
    activeSearch = active;
    SendMessageW(input, EM_HIDESELECTION, searchResults != nullptr, 0);
    projectFindMarkers();
    paintScrollbars(input);
}
void Editor::revealFind(uint32_t start, uint32_t length) {
    CHARRANGE selected{(LONG)start, (LONG)(start + length)};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selected);
    SendMessageW(input, EM_SCROLLCARET, 0, 0);
    if (live && synchronized)
        PostMessageW(owner, EditorScroll, 0, 0);
}
void Editor::presentFind() {
    paintFindHighlights();
    UpdateWindow(input);
}
// Temporary TOM background effects do not enter the document's undo stream.
static void temporaryFindBackground(ITextDocument *tom, LONG start, LONG end, LONG color) {
    if (end <= start)
        return;
    Microsoft::WRL::ComPtr<ITextRange> range;
    Microsoft::WRL::ComPtr<ITextFont> font;
    if (SUCCEEDED(tom->Range(start, end, &range)) && SUCCEEDED(range->GetFont(&font))) {
        font->Reset(tomApplyTmp);
        font->SetBackColor(color);
        font->Reset(tomApplyNow);
    }
}
void Editor::clearFindHighlights() {
    if (searchFormatTo <= searchFormatFrom)
        return;
    Microsoft::WRL::ComPtr<IRichEditOle> ole;
    SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
    Microsoft::WRL::ComPtr<ITextDocument> tom;
    if (ole && SUCCEEDED(ole.As(&tom))) {
        bool old = updating;
        updating = true;
        auto modified = SendMessageW(input, EM_GETMODIFY, 0, 0);
        tom->Undo(tomSuspend, nullptr);
        temporaryFindBackground(tom.Get(), searchFormatFrom, searchFormatTo, nativeColors(dark).background);
        tom->Undo(tomResume, nullptr);
        SendMessageW(input, EM_SETMODIFY, modified, 0);
        updating = old;
    }
    searchFormatFrom = searchFormatTo = 0;
}
void Editor::projectFindMarkers() {
    searchMarkerRows.clear();
    searchActiveRow = -1;
    if (!searchResults)
        return;
    auto track = scrollTrack(input, SB_VERT);
    int extent = std::max(1L, track.bottom - track.top - 1), previous = -1;
    for (auto line : searchResults->lines) {
        int y = (int)((uint64_t)line * extent / std::max(1u, searchResults->totalLines));
        if (y != previous)
            searchMarkerRows.push_back(y);
        previous = y;
    }
    if (activeSearch != UINT32_MAX && !searchResults->lines.empty()) {
        auto line = SendMessageW(input, EM_EXLINEFROMCHAR, 0, activeSearch);
        searchActiveRow = (int)(line * extent / std::max(1u, searchResults->totalLines));
    }
}
void Editor::paintFindHighlights() {
    if (paintingFind || !searchResults || preview || !ready)
        return;
    paintingFind = true;
    clearFindHighlights();
    Microsoft::WRL::ComPtr<IRichEditOle> ole;
    SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
    Microsoft::WRL::ComPtr<ITextDocument> tom;
    if (ole && SUCCEEDED(ole.As(&tom))) {
        RECT rect;
        GetClientRect(input, &rect);
        POINT a{0, 0}, b{rect.right, rect.bottom};
        auto from = (LONG)SendMessageW(input, EM_CHARFROMPOS, 0, (LPARAM)&a);
        auto to = (LONG)SendMessageW(input, EM_CHARFROMPOS, 0, (LPARAM)&b) + 1;
        // Keep the horizontal viewport's starting character: returning to the
        // line start would miss matches far to the right on very long lines.
        to = std::min(to + 1, from + 32768);
        bool old = updating;
        updating = true;
        auto modified = SendMessageW(input, EM_GETMODIFY, 0, 0);
        tom->Undo(tomSuspend, nullptr);
        auto length = searchResults->length;
        searchResults->visible(
            (uint32_t)std::max(0L, from), (uint32_t)std::max(0L, to), [&](uint32_t begin, uint32_t end) {
                temporaryFindBackground(tom.Get(), (LONG)begin, (LONG)end, nativeColors(dark).match);
                searchFormatFrom = searchFormatTo ? std::min(searchFormatFrom, (LONG)begin) : (LONG)begin;
                searchFormatTo = std::max(searchFormatTo, (LONG)end);
            });
        if (activeSearch != UINT32_MAX && activeSearch < (uint32_t)std::max(0L, to) &&
            activeSearch + length > (uint32_t)std::max(0L, from))
            temporaryFindBackground(tom.Get(), (LONG)activeSearch, (LONG)(activeSearch + length),
                                    nativeColors(dark).currentMatch);
        tom->Undo(tomResume, nullptr);
        SendMessageW(input, EM_SETMODIFY, modified, 0);
        updating = old;
    }
    paintingFind = false;
    InvalidateRect(input, nullptr, FALSE);
}
bool Editor::dialogMessage(MSG &msg) {
    return findDialog && IsDialogMessageW(findDialog, &msg);
}
void Editor::findReplace(bool replacing) {
    if (!replacing) {
        find();
        return;
    }
    SendMessageW(owner, EditorReplace, 0, 0);
    if (!ready || saving)
        return;
    if (preview)
        togglePreview();
    if (findDialog)
        DestroyWindow(findDialog);
    findState = {sizeof(findState)};
    findState.hwndOwner = panel;
    findState.Flags = replaceFindFlags;
    findState.lpstrFindWhat = findBuffer.data();
    findState.wFindWhatLen = (WORD)findBuffer.size();
    findState.lpstrReplaceWith = replaceBuffer.data();
    findState.wReplaceWithLen = (WORD)replaceBuffer.size();
    findDialog = replacing ? ReplaceTextW(&findState) : FindTextW(&findState);
    if (findDialog)
        themeDialog(findDialog, dark);
}
void Editor::findAction(DWORD flags) {
    if (flags & FR_DIALOGTERM) {
        findDialog = nullptr;
        return;
    }
    if (!ready || saving || !findBuffer[0])
        return;
    auto options = flags & (FR_DOWN | FR_MATCHCASE | FR_WHOLEWORD);
    if (flags & FR_REPLACEALL) {
        if (auxiliary)
            return;
        captureText();
        auto result = std::make_shared<Auxiliary>();
        result->kind = Auxiliary::ReplaceAll;
        result->revision = revision;
        auxiliary = result;
        auto source = cachedText;
        std::wstring query = findBuffer.data(), replacement = replaceBuffer.data();
        startJob(result, [result, source = std::move(source), query = std::move(query),
                          replacement = std::move(replacement), options] {
            result->text = replaceMatches(source, query, replacement, !!(options & FR_MATCHCASE),
                                          !!(options & FR_WHOLEWORD), result->cancel);
        });
        return;
    }
    CHARRANGE selection;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selection);
    // Rich Edit uses different word boundaries for underscores and some
    // scripts. Find Next, Replace and Replace All must agree on every match.
    std::wstring_view query = findBuffer.data();
    SearchOptions searchOptions{!!(options & FR_MATCHCASE), !!(options & FR_WHOLEWORD)};
    captureText();
    if ((flags & FR_REPLACE) && selection.cpMax - selection.cpMin == (LONG)query.size() &&
        matchesAt(cachedText, query, selection.cpMin, searchOptions)) {
        SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)replaceBuffer.data());
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selection);
        captureText();
    }
    bool backward = !(flags & FR_DOWN);
    const std::atomic_bool stop{false};
    auto result = findMatch(cachedText, query, backward ? selection.cpMin : selection.cpMax, backward, stop,
                            searchOptions);
    if (result >= 0) {
        CHARRANGE match{result, result + (LONG)query.size()};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&match);
        SendMessageW(input, EM_SCROLLCARET, 0, 0);
    } else
        themedMessageBox(owner, L"No matches.", L"Find in source", MB_OK | MB_ICONINFORMATION);
    // Keep the modeless search dialog focused for repeated keyboard searches.
}
void Editor::outline() {
    if (outlineRevision != revision) {
        check();
        themedMessageBox(owner, L"The outline is updating. Try again after validation finishes.",
                         L"Document outline", MB_OK);
        return;
    }
    if (headings.empty()) {
        themedMessageBox(owner, L"This document has no headings.", L"Document outline", MB_OK);
        return;
    }
    CHARRANGE caret{};
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&caret);
    auto next = std::upper_bound(headings.begin(), headings.end(), (size_t)std::max(0L, caret.cpMin),
                                 [](size_t at, const HeadingEntry &entry) { return at < entry.offset; });
    auto current = next == headings.begin() ? 0 : (size_t)(next - headings.begin() - 1);
    auto choice = chooseItem(
        owner, L"Document outline", L"Go to", headings.size(),
        [&](size_t i) {
            const auto &h = headings[i];
            return PickerItem{h.title.empty() ? std::wstring_view(L"Untitled heading")
                                              : std::wstring_view(h.title),
                              {},
                              h.level};
        },
        current);
    if (choice)
        sourceAtHeading(*choice);
}
void Editor::sourceAtHeading(size_t index) {
    if (outlineRevision != revision || index >= headings.size())
        return;
    sourceAt(headings[index].offset);
}
void Editor::sourceAt(size_t offset, size_t additionalLines) {
    if (outlineRevision != revision || offset > cachedText.size() || saving)
        return;
    for (size_t i = 0; i < additionalLines; ++i) {
        auto next = cachedText.find(L'\n', offset);
        if (next == cachedText.npos)
            break;
        offset = next + 1;
    }
    if (preview) {
        togglePreview();
        restoreScroll = false;
        revealSource = true;
    }
    CHARRANGE range{(LONG)offset, (LONG)offset};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&range);
    SendMessageW(input, EM_SCROLLCARET, 0, 0);
    focus();
}
void Editor::toggleTask(uint32_t offset) {
    if (!canToggleTask() || !textCurrent || !offset || offset + 1 >= cachedText.size() ||
        cachedText[offset - 1] != L'[' || cachedText[offset + 1] != L']')
        return;
    auto mark = cachedText[offset];
    if (mark != L' ' && mark != L'x' && mark != L'X')
        return;
    CHARRANGE selection{}, marker{(LONG)offset, (LONG)offset + 1};
    POINT scroll{};
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selection);
    SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    syncing = true;
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&marker);
    SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)(mark == L' ' ? L"x" : L" "));
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selection);
    SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
    syncing = false;
    KillTimer(panel, 2);
    check();
    focus();
}
bool Editor::smartEnter() {
    if (!ready || saving || preview)
        return false;
    CHARRANGE range;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
    if (range.cpMin != range.cpMax)
        return false;
    auto paragraph = sourceParagraph(input, range.cpMin);
    if (!paragraph)
        return false;
    LONG start = paragraph->cpMin;
    auto state = fenceAt(start);
    if (!state)
        return false;
    auto length = (size_t)(paragraph->cpMax - start);
    if (length > 32766)
        return false;
    std::wstring text(length + 2, L'\0');
    TEXTRANGEW get{{start, paragraph->cpMax}, text.data()};
    auto n = SendMessageW(input, EM_GETTEXTRANGE, 0, (LPARAM)&get);
    text.resize((size_t)n);
    // Rich Edit includes its paragraph terminator, even on the final line.
    if (text.ends_with(L'\r'))
        text.pop_back();
    auto next = scanFenceLine(text, *state);
    if (next.marker || (state->marker && !state->quotes && !state->indent))
        return false;
    auto edit = continueMarkdown(text, (size_t)(range.cpMin - start));
    if (!edit)
        return false;
    // This bounded edit does not require capturing the document on the typing path.
    edit->start += start;
    CHARRANGE target{(LONG)edit->start, (LONG)(edit->start + edit->length)};
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&target);
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    changeFrom = edit->start;
    SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)edit->replacement.c_str());
    changeFrom = SIZE_MAX;
    SendMessageW(input, EM_STOPGROUPTYPING, 0, 0);
    return true;
}
std::optional<FenceState> Editor::fenceAt(LONG start) {
    if (start < 0)
        return {};
    size_t anchor = std::min<size_t>(dirtyFrom, (size_t)start);
    // Only the unchanged prefix before dirtyFrom is consulted. It is
    // identical in the captured source and the last analyzed revision.
    auto source = std::wstring_view(cachedText);
    if ((size_t)start <= dirtyFrom && (size_t)start <= source.size()) {
        FenceState state;
        auto it =
            std::upper_bound(fences.begin(), fences.end(), (size_t)start,
                             [](size_t offset, const FencePoint &point) { return offset < point.offset; });
        if (it != fences.begin())
            state = (--it)->state;
        return state;
    }
    anchor = std::min(anchor, source.size());
    if (anchor) {
        auto previous = source.rfind(L'\n', anchor - 1);
        anchor = previous == source.npos ? 0 : previous + 1;
    }
    FenceState state;
    if (!fences.empty()) {
        auto it =
            std::upper_bound(fences.begin(), fences.end(), anchor,
                             [](size_t offset, const FencePoint &point) { return offset < point.offset; });
        if (it != fences.begin())
            state = (--it)->state;
    }
    if ((size_t)start - anchor > 32768)
        return {};
    std::wstring text((size_t)start - anchor + 1, L'\0');
    TEXTRANGEW range{{(LONG)anchor, start}, text.data()};
    text.resize((size_t)SendMessageW(input, EM_GETTEXTRANGE, 0, (LPARAM)&range));
    for (size_t at = 0; at < text.size();) {
        auto end = text.find_first_of(L"\r\n", at);
        if (end == text.npos)
            end = text.size();
        state = scanFenceLine(std::wstring_view(text).substr(at, end - at), state);
        at = end + 1;
        if (end < text.size() && text[end] == '\r' && at < text.size() && text[at] == '\n')
            ++at;
    }
    return state;
}
void Editor::tableAction(TableAction action) {
    if (preview)
        togglePreview();
    captureText();
    CHARRANGE range;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
    auto edit = editTable(cachedText, range.cpMin, action);
    if (edit)
        replace(*edit);
    else
        themedMessageBox(
            owner,
            L"Place the caret in a Markdown table. Header rows and the final column cannot be deleted.",
            L"Edit table", MB_OK);
}
double Editor::sourcePosition() const {
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS};
    if (GetScrollInfo(input, SB_VERT, &info)) {
        int last = info.nMax - (int)info.nPage + 1;
        // The first visible line at the source's end can still precede tall
        // rendered tables/images. Match document ends at this boundary only.
        // Rich Edit can clamp one pixel below the inclusive scrollbar limit.
        if (last > info.nMin && info.nPos > info.nMin && info.nPos >= last - 1)
            return (double)liveLength;
    }
    LONG line = (LONG)SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0);
    LONG start = (LONG)SendMessageW(input, EM_LINEINDEX, line, 0);
    LONG next = (LONG)SendMessageW(input, EM_LINEINDEX, line + 1, 0);
    POINTL a{}, b{};
    SendMessageW(input, EM_POSFROMCHAR, (WPARAM)&a, start);
    if (next < 0)
        return std::max(0L, start);
    SendMessageW(input, EM_POSFROMCHAR, (WPARAM)&b, next);
    RECT rect{};
    SendMessageW(input, EM_GETRECT, 0, (LPARAM)&rect);
    return start + std::clamp((double)(rect.top - a.y) / std::max(1L, b.y - a.y), 0., 1.) * (next - start);
}
void Editor::previewScroll(double position) {
    if (!canSynchronize() || syncing)
        return;
    LONG at = (LONG)std::clamp(position, 0., (double)liveLength);
    LONG line = (LONG)SendMessageW(input, EM_EXLINEFROMCHAR, 0, at);
    LONG start = (LONG)SendMessageW(input, EM_LINEINDEX, line, 0);
    LONG next = (LONG)SendMessageW(input, EM_LINEINDEX, line + 1, 0);
    POINTL a{}, b{};
    SendMessageW(input, EM_POSFROMCHAR, (WPARAM)&a, start);
    if (next >= 0)
        SendMessageW(input, EM_POSFROMCHAR, (WPARAM)&b, next);
    RECT rect{};
    SendMessageW(input, EM_GETRECT, 0, (LPARAM)&rect);
    POINT point{};
    SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&point);
    LONG previousY = point.y;
    point.y +=
        a.y - rect.top + (next > start ? (LONG)((position - start) / (next - start) * (b.y - a.y)) : 0);
    point.y = std::max(0L, point.y);
    if (point.y == previousY)
        return;
    syncing = true;
    SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&point);
    syncing = false;
}
void Editor::highlight() {
    if (preview || !ready || saving)
        return;
    Microsoft::WRL::ComPtr<IRichEditOle> ole;
    SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
    Microsoft::WRL::ComPtr<ITextDocument> tom;
    if (!ole || FAILED(ole.As(&tom)))
        return;
    RECT rect;
    GetClientRect(input, &rect);
    if (rect.right < 1 || rect.bottom < 1)
        return;
    LONG first = (LONG)SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0);
    auto atPoint = [&](LONG x, LONG y) {
        POINT point{x, y};
        ClientToScreen(input, &point);
        Microsoft::WRL::ComPtr<ITextRange> range;
        LONG at = 0;
        if (SUCCEEDED(tom->RangeFromPoint(point.x, point.y, &range)))
            range->GetStart(&at);
        return at;
    };
    LONG bottomChar = atPoint(rect.right - 1, rect.bottom - 1);
    LONG last = std::max(first, (LONG)SendMessageW(input, EM_EXLINEFROMCHAR, 0, bottomChar));
    last = std::min(last, first + 200);
    CHARRANGE selected;
    SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selected);
    POINT scroll{};
    SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    bool old = updating;
    updating = true;
    LRESULT modified = SendMessageW(input, EM_GETMODIFY, 0, 0);
    tom->Undo(tomSuspend, nullptr);
    SendMessageW(input, WM_SETREDRAW, FALSE, 0);
    auto color = [&](LONG a, LONG b, COLORREF c) {
        CHARRANGE r{a, b};
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&r);
        CHARFORMAT2W f{sizeof(f)};
        f.dwMask = CFM_COLOR;
        f.crTextColor = c;
        SendMessageW(input, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&f);
    };
    try {
        size_t budget = 32768;
        struct VisibleRange {
            LONG lineStart, start, end;
        };
        std::vector<VisibleRange> ranges;
        for (LONG line = first; line <= last && budget; ++line) {
            LONG lineStart = (LONG)SendMessageW(input, EM_LINEINDEX, line, 0);
            if (lineStart < 0)
                break;
            LONG lineEnd = lineStart + (LONG)SendMessageW(input, EM_LINELENGTH, lineStart, 0);
            if (lineEnd <= lineStart)
                continue;
            POINTL origin{};
            Microsoft::WRL::ComPtr<ITextRange> lineRange;
            if (FAILED(tom->Range(lineStart, lineStart, &lineRange)) ||
                FAILED(
                    lineRange->GetPoint(tomStart | tomClientCoord | tomAllowOffClient, &origin.x, &origin.y)))
                continue;
            LONG y = std::clamp(origin.y + 1, 0L, rect.bottom - 1);
            LONG start = std::clamp(atPoint(1, y) - 128, lineStart, lineEnd);
            LONG end = std::clamp(atPoint(rect.right - 1, y) + 128, start, lineEnd);
            end = std::min(end, start + (LONG)budget);
            if (end == start)
                continue;
            budget -= end - start;
            ranges.push_back({lineStart, start, end});
        }
        // Selection-based formatting can reveal text. Resolve the complete viewport first.
        for (auto [lineStart, start, end] : ranges) {
            std::wstring text((size_t)(end - start) + 1, L'\0');
            TEXTRANGEW get{{start, end}, text.data()};
            text.resize((size_t)SendMessageW(input, EM_GETTEXTRANGE, 0, (LPARAM)&get));
            color(start, end, nativeColors(dark).text);
            auto paragraph = sourceParagraph(input, lineStart);
            auto logicalStart = paragraph ? paragraph->cpMin : lineStart;
            auto state = fenceAt(logicalStart);

            if (highlighting && !contrastMode && state)
                for (auto &span : syntaxSpans(text, *state, start != logicalStart)) {
                    COLORREF colors[] = {nativeColors(dark).accent,
                                         dark ? RGB(220, 176, 132) : RGB(152, 74, 20),
                                         dark ? RGB(143, 170, 144) : RGB(72, 114, 76)};
                    color(start + (LONG)span.start, start + (LONG)(span.start + span.length),
                          colors[span.color - 1]);
                }
        }
    } catch (...) {
        SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selected);
        SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
        SendMessageW(input, EM_SETMODIFY, modified, 0);
        SendMessageW(input, WM_SETREDRAW, TRUE, 0);
        tom->Undo(tomResume, nullptr);
        updating = old;
        throw;
    }
    SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&selected);
    SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
    SendMessageW(input, EM_SETMODIFY, modified, 0);
    SendMessageW(input, WM_SETREDRAW, TRUE, 0);
    tom->Undo(tomResume, nullptr);
    updating = old;
    paintFindHighlights();
    InvalidateRect(input, nullptr, FALSE);
}
void Editor::retireRecovery() {
    if (!recovery)
        return;
    // Allocate the next checkpoint lazily. Recovery storage being unavailable
    // must never turn a completed file save into an editor error.
    auto old = std::move(recovery);
    std::erase_if(retiredRecovery, [](auto &weak) { return weak.expired(); });
    retiredRecovery.emplace_back(old);
    if (!submitWork([old]() noexcept { old->clear(true); }))
        old->clear(true);
}
void Editor::checkpoint() {
    if (saving || !ready || recoveryJob) {
        SetTimer(panel, 3, 500, nullptr);
        checkpointScheduled = true;
        return;
    }
    captureText();
    const bool dirty = modified();
    if (!dirty && !recovery)
        return;
    auto result = std::make_shared<Auxiliary>();
    result->revision = revision;
    if (!recovery) {
        try {
            recovery = std::make_shared<DraftRecovery>();
        } catch (const std::exception &error) {
            result->error = fromUtf8(error.what());
            result->done = true;
            recoveryJob = result;
            return;
        }
    }
    auto state = recovery;
    auto text = dirty ? cachedText : std::wstring{};
    auto path = linkBase();
    recoveryJob = result;
    startJob(result, [state, result, text = std::move(text), path, dirty] {
        if (dirty)
            state->write(text, path);
        else
            state->clear();
    });
}
void Editor::discoverDrafts() {
    auto result = std::make_shared<Auxiliary>();
    discoveryJob = result;
    startJob(result, [result] { result->drafts = DraftRecovery::list(); });
}
void Editor::recover() {
    if (auxiliary || !ready)
        return;
    captureText();
    if (modified()) {
        themedMessageBox(owner, L"Save or finish this draft, then open a new file to recover another draft.",
                         L"Recover draft", MB_OK);
        return;
    }
    auto result = std::make_shared<Auxiliary>();
    result->kind = Auxiliary::Recover;
    result->revision = revision;
    auxiliary = result;
    startJob(result, [result] { result->drafts = DraftRecovery::list(); });
}
void Editor::exportDocument(bool print) {
    if (auxiliary || !ready || saving)
        return;
    captureText();
    if (print) {
        PRINTDLGW dialog{sizeof(dialog)};
        dialog.hwndOwner = owner;
        dialog.Flags = PD_RETURNDC | PD_USEDEVMODECOPIESANDCOLLATE | PD_NOPAGENUMS | PD_NOSELECTION;
        if (!themedPrint(&dialog))
            return;
        bool pdf = false;
        if (dialog.hDevNames) {
            auto names = (DEVNAMES *)GlobalLock(dialog.hDevNames);
            if (names) {
                pdf = wcsstr((wchar_t *)names + names->wDeviceOffset, L"Microsoft Print to PDF") != nullptr;
                GlobalUnlock(dialog.hDevNames);
            }
        }
        if (dialog.hDevMode)
            GlobalFree(dialog.hDevMode);
        if (dialog.hDevNames)
            GlobalFree(dialog.hDevNames);
        std::filesystem::path destination;
        if (pdf) {
            wchar_t path[32768] = L"Document.pdf";
            OPENFILENAMEW chooser{sizeof(chooser)};
            chooser.hwndOwner = owner;
            chooser.lpstrFile = path;
            chooser.nMaxFile = 32768;
            chooser.lpstrFilter = L"PDF document\0*.pdf\0";
            chooser.lpstrDefExt = L"pdf";
            chooser.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetSaveFileNameW(&chooser)) {
                DeleteDC(dialog.hDC);
                return;
            }
            destination = path;
            auto extension = destination.extension().wstring();
            CharLowerBuffW(extension.data(), (DWORD)extension.size());
            if (extension != L".pdf") {
                DeleteDC(dialog.hDC);
                themedMessageBox(owner, L"Choose a filename ending in .pdf.", L"Print / PDF", MB_OK);
                return;
            }
            if (!filePath.empty()) {
                std::error_code ec;
                if (std::filesystem::equivalent(filePath, destination, ec)) {
                    DeleteDC(dialog.hDC);
                    themedMessageBox(owner, L"Choose a separate PDF file to keep the source intact.",
                                     L"Print / PDF", MB_OK);
                    return;
                }
            }
        }
        auto result = std::make_shared<Auxiliary>();
        result->kind = Auxiliary::Export;
        result->print = true;
        result->path = destination;
        auxiliary = result;
        auto text = cachedText;
        auto original = linkBase();
        HDC printer = dialog.hDC;
        result->printer = printer;
        startJob(result, [result, text = std::move(text), original, printer] {
            auto document = parse(text, &result->cancel);
            document.path = original;
            printDocument(document, printer, result->path, &result->cancel);
            result->changed = true;
            {
                std::lock_guard lock(result->printerMutex);
                DeleteDC(printer);
                result->printer = nullptr;
            }
        });
        return;
    }
    auto target = chooseSaveTarget(
        owner, filePath.empty() ? L"Untitled.html" : filePath.stem().wstring() + L".html", true);
    if (!target)
        return;
    auto original = linkBase();
    if (!original.empty()) {
        std::error_code ec;
        if (std::filesystem::equivalent(original, target->path, ec) ||
            CompareStringOrdinal(std::filesystem::absolute(original).lexically_normal().c_str(), -1,
                                 std::filesystem::absolute(target->path).lexically_normal().c_str(), -1,
                                 TRUE) == CSTR_EQUAL) {
            themedMessageBox(owner, L"Choose a separate HTML file to keep the Markdown source intact.",
                             L"Export HTML", MB_OK | MB_ICONINFORMATION);
            return;
        }
    }
    auto result = std::make_shared<Auxiliary>();
    result->kind = Auxiliary::Export;
    result->path = target->path;
    auxiliary = result;
    auto text = cachedText;
    startJob(result, [result, text = std::move(text), original, target = std::move(*target)] {
        FileBaseline expected = readBaseline(result->path);
        if (!target.matches(expected.stamp))
            throw std::runtime_error("The HTML destination changed. Export again to choose a destination.");
        auto document = parse(text, &result->cancel);
        document.path = original;
        auto bytes = exportHtml(document);
        if (result->cancel.load())
            throw std::runtime_error("Export cancelled.");
        auto saved = saveDraft(result->path, fromUtf8(bytes), expected, {}, true);
        if (saved.status != SaveResult::Saved)
            throw std::runtime_error("Could not export HTML. The destination may have changed.");
        result->changed = true;
    });
}
bool Editor::addImage(const std::filesystem::path &path) {
    auto ext = path.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), towlower);
    if (ext != L".png" && ext != L".jpg" && ext != L".jpeg" && ext != L".gif" && ext != L".svg" &&
        ext != L".bmp" && ext != L".webp")
        return false;
    if (auxiliary || !ready || saving) {
        themedMessageBox(owner, L"Another editor action is still running. Add the image when it finishes.",
                         L"Add image", MB_OK);
        return true;
    }
    if (filePath.empty()) {
        themedMessageBox(owner, L"Save the Markdown file first so its images have a stable assets folder.",
                         L"Add image", MB_OK);
        return true;
    }
    auto result = std::make_shared<Auxiliary>();
    result->kind = Auxiliary::Image;
    auxiliary = result;
    auto document = filePath;
    startJob(result, [result, path, document] { result->path = copyImageAsset(path, document); });
    return true;
}
bool Editor::pasteImage() {
    if (!ready || saving)
        return false;
    UINT png = RegisterClipboardFormatW(L"PNG");
    if (!IsClipboardFormatAvailable(CF_DIB) && !IsClipboardFormatAvailable(png) &&
        !IsClipboardFormatAvailable(CF_HDROP))
        return false;
    if (auxiliary) {
        themedMessageBox(owner, L"Another editor action is still running. Paste the image when it finishes.",
                         L"Paste image", MB_OK);
        return true;
    }
    if (!OpenClipboard(panel))
        return false;
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        auto drop = (HDROP)GetClipboardData(CF_HDROP);
        wchar_t path[32768]{};
        DragQueryFileW(drop, 0, path, 32768);
        CloseClipboard();
        return addImage(path);
    }
    if (filePath.empty()) {
        CloseClipboard();
        themedMessageBox(owner, L"Save the Markdown file before pasting an image.", L"Paste image", MB_OK);
        return true;
    }
    bool isPng = IsClipboardFormatAvailable(png) != FALSE;
    auto data = GetClipboardData(isPng ? png : CF_DIB);
    size_t size = data ? GlobalSize(data) : 0;
    auto ptr = data ? GlobalLock(data) : nullptr;
    std::vector<BYTE> bytes;
    if (ptr && size && size <= 64 * 1024 * 1024)
        bytes.assign((BYTE *)ptr, (BYTE *)ptr + size);
    if (ptr)
        GlobalUnlock(data);
    CloseClipboard();
    if (bytes.empty())
        throw std::runtime_error("The clipboard image is unavailable or larger than 64 MiB.");
    auto result = std::make_shared<Auxiliary>();
    result->kind = Auxiliary::Image;
    auxiliary = result;
    auto document = filePath;
    startJob(result, [result, document, bytes = std::move(bytes), isPng]() mutable {
        HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            using Microsoft::WRL::ComPtr;
            auto require = [](HRESULT status) {
                if (FAILED(status))
                    throw std::runtime_error("Windows could not encode the clipboard image.");
            };
            if (!isPng) {
                if (bytes.size() < sizeof(BITMAPINFOHEADER))
                    throw std::runtime_error("Invalid clipboard bitmap.");
                auto &header = *(BITMAPINFOHEADER *)bytes.data();
                if (header.biSize < sizeof(header) || header.biSize > bytes.size() || header.biWidth <= 0 ||
                    header.biWidth > 16384 || header.biHeight == 0 || header.biHeight < -16384 ||
                    header.biHeight > 16384 ||
                    (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS))
                    throw std::runtime_error("Unsupported clipboard bitmap dimensions or encoding.");
                size_t colors = header.biClrUsed ? header.biClrUsed
                                                 : (header.biBitCount <= 8 ? (1u << header.biBitCount) : 0);
                if (colors > 256)
                    throw std::runtime_error("Invalid clipboard bitmap palette.");
                size_t offset = header.biSize + colors * 4 +
                                ((header.biSize == 40 && header.biCompression == BI_BITFIELDS) ? 12 : 0);
                if (offset > bytes.size())
                    throw std::runtime_error("Incomplete clipboard bitmap.");
                BITMAPFILEHEADER file{0x4d42, (DWORD)(sizeof(BITMAPFILEHEADER) + bytes.size()), 0, 0,
                                      (DWORD)(sizeof(BITMAPFILEHEADER) + offset)};
                bytes.insert(bytes.begin(), (BYTE *)&file, (BYTE *)&file + sizeof(file));
            }
            ComPtr<IWICImagingFactory> factory;
            require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&factory)));
            ComPtr<IStream> inputStream;
            inputStream.Attach(SHCreateMemStream(bytes.data(), (UINT)bytes.size()));
            if (!inputStream)
                throw std::runtime_error("Could not read clipboard image.");
            ComPtr<IWICBitmapDecoder> decoder;
            require(factory->CreateDecoderFromStream(inputStream.Get(), nullptr,
                                                     WICDecodeMetadataCacheOnDemand, &decoder));
            ComPtr<IWICBitmapFrameDecode> frame;
            require(decoder->GetFrame(0, &frame));
            UINT width = 0, height = 0;
            require(frame->GetSize(&width, &height));
            if (!width || !height || width > 16384 || height > 16384 ||
                (uint64_t)width * height > 32 * 1024 * 1024)
                throw std::runtime_error("Clipboard image exceeds the 32 megapixel limit.");
            auto folder =
                std::filesystem::absolute(document).parent_path() / (document.stem().wstring() + L".assets");
            std::filesystem::create_directories(folder);
            static std::atomic_uint counter = 0;
            result->path =
                folder / (L"image-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                          std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++counter) + L".png");
            ComPtr<IWICStream> stream;
            require(factory->CreateStream(&stream));
            require(stream->InitializeFromFilename(result->path.c_str(), GENERIC_WRITE));
            ComPtr<IWICBitmapEncoder> encoder;
            require(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
            require(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
            ComPtr<IWICBitmapFrameEncode> output;
            require(encoder->CreateNewFrame(&output, nullptr));
            require(output->Initialize(nullptr));
            require(output->SetSize(width, height));
            WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
            require(output->SetPixelFormat(&format));
            require(output->WriteSource(frame.Get(), nullptr));
            require(output->Commit());
            require(encoder->Commit());
        } catch (const std::exception &e) {
            result->error = fromUtf8(e.what());
            if (!result->path.empty()) {
                std::error_code ec;
                std::filesystem::remove(result->path, ec);
            }
        }
        if (SUCCEEDED(com))
            CoUninitialize();
    });
    return true;
}
void Editor::toolsPoll() {
    if (discoveryJob && discoveryJob->done.load(std::memory_order_acquire)) {
        auto found = std::move(discoveryJob);
        bool show = !found->drafts.empty() && recoveredSnapshot.empty();
        if (recoveryAvailable != show) {
            recoveryAvailable = show;
            layout();
        }
    }
    if (recoveryJob && recoveryJob->done.load(std::memory_order_acquire)) {
        auto result = std::move(recoveryJob);
        if (!result->error.empty() && !recoveryErrorShown) {
            recoveryErrorShown = true;
            themedMessageBox(
                owner,
                (L"Your draft is still open, but crash recovery could not be updated.\n\n" + result->error)
                    .c_str(),
                L"Draft recovery", MB_OK | MB_ICONWARNING);
        } else if (result->error.empty())
            recoveryErrorShown = false;
        if (result->revision != revision) {
            SetTimer(panel, 3, 500, nullptr);
            checkpointScheduled = true;
        }
    }
    if (!auxiliary || !auxiliary->done.load(std::memory_order_acquire))
        return;
    if (saving && (auxiliary->kind == Auxiliary::Image || auxiliary->kind == Auxiliary::ReplaceAll ||
                   auxiliary->kind == Auxiliary::Reload || auxiliary->kind == Auxiliary::Recover ||
                   auxiliary->kind == Auxiliary::Restore))
        return;
    auto result = std::move(auxiliary);
    if (result->cancel.load() && !result->changed)
        return;
    if (!result->error.empty()) {
        themedMessageBox(owner, result->error.c_str(), L"Markdown editor", MB_OK | MB_ICONERROR);
        return;
    }
    if (result->kind == Auxiliary::Statistics) {
        if (result->revision == revision)
            themedMessageBox(owner, result->text.c_str(), L"Document statistics", MB_OK);
    } else if (result->kind == Auxiliary::Image) {
        if (preview)
            togglePreview();
        captureText();
        CHARRANGE range;
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&range);
        auto relative = result->path.lexically_relative(std::filesystem::absolute(filePath).parent_path());
        replace(insertMarkdown(cachedText, range.cpMin, range.cpMax, Insert::Image, 0, 0,
                               L"Image description",
                               markdownFileDestination(relative.empty() ? result->path : relative)));
    } else if (result->kind == Auxiliary::Export) {
        if (result->print) {
            themedMessageBox(owner, L"The document has been sent to the selected printer.", L"Print / PDF",
                             MB_OK);
        } else
            themedMessageBox(owner, L"HTML document exported.", L"Export HTML", MB_OK);
    } else if (result->kind == Auxiliary::ReplaceAll) {
        if (result->revision != revision) {
            themedMessageBox(
                owner,
                L"The source changed while replacements were being prepared. Run Replace All again "
                L"to apply it to the current draft.",
                L"Replace all", MB_OK);
            return;
        }
        captureText();
        if (preview)
            togglePreview();
        replace({0, cachedText.size(), std::move(result->text), 0, 0});
    } else if (result->kind == Auxiliary::Reload) {
        if (result->revision != revision || saving)
            return;
        if (preview)
            togglePreview();
        auto text = std::move(result->text);
        setSourceText(text);
        baseline = std::make_shared<FileBaseline>(std::move(result->baseline));
        baselineText = cachedText = std::move(text);
        resetCapture();
        diskStamp = result->stamp;
        textCurrent = true;
        externalChanged = false;
        needsFirstSave = false;
        ++revision;
        dirtyFrom = 0;
        if (job && job->kind == Job::Validate) {
            job->cancel = true;
            job.reset();
        }
        acceptAnalysis(*result);
        PostMessageW(owner, EditorSaved, 0, 0);
        title();
        retireRecovery();
    } else if (result->kind == Auxiliary::Recover) {
        if (result->revision != revision || modified() || saving)
            return;
        if (result->drafts.empty()) {
            recoveryAvailable = false;
            layout();
            themedMessageBox(owner, L"No recoverable drafts were found.", L"Recover draft", MB_OK);
            return;
        }
        std::vector<std::pair<std::wstring, std::wstring>> entries;
        for (const auto &draft : result->drafts) {
            FILETIME utc{(DWORD)draft.modified, (DWORD)(draft.modified >> 32)}, local{};
            SYSTEMTIME date{};
            FileTimeToLocalFileTime(&utc, &local);
            FileTimeToSystemTime(&local, &date);
            wchar_t stamp[80]{};
            swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d  ·  %llu KB  ·  ", date.wYear, date.wMonth,
                       date.wDay, date.wHour, date.wMinute, (draft.bytes + 1023) / 1024);
            auto name = draft.original.empty() ? L"Untitled" : draft.original.filename().wstring();
            if (draft.original.empty() && !draft.excerpt.empty())
                name += L" — " + draft.excerpt;
            entries.emplace_back(stamp + name, draft.original.wstring() + L"\r\n" + draft.excerpt);
        }
        auto choice = chooseItem(owner, L"Recover draft", L"Recover", entries.size(),
                                 [&](size_t i) { return PickerItem{entries[i].first, entries[i].second}; });
        if (!choice || modified() || saving || result->revision != revision)
            return;
        auto selected = result->drafts[*choice].snapshot;
        auto restore = std::make_shared<Auxiliary>();
        restore->kind = Auxiliary::Restore;
        restore->revision = revision;
        auxiliary = restore;
        startJob(restore, [restore, selected] { restore->drafts.push_back(DraftRecovery::read(selected)); });
    } else if (result->kind == Auxiliary::Restore) {
        if (result->revision != revision || modified() || saving || result->drafts.empty())
            return;
        auto &draft = result->drafts.front();
        if (draft.text.find(L'\0') != draft.text.npos)
            throw std::runtime_error(
                "This recovery file contains null characters and cannot be edited safely.");
        if (preview)
            togglePreview();
        setSourceText(draft.text);
        recoveredSnapshot = draft.snapshot;
        recoveryAvailable = false;
        layout();
        recoveredBase = draft.original;
        filePath.clear();
        baseline = std::make_shared<FileBaseline>();
        baselineText.clear();
        cachedText = std::move(draft.text);
        resetCapture();
        textCurrent = true;
        needsFirstSave = true;
        ++revision;
        dirtyFrom = 0;
        check();
        title();
        checkpoint();
        themedMessageBox(owner,
                         L"Recovered into an unsaved document. Use Save As to choose its destination; the "
                         L"original file has not been changed.",
                         L"Recovered draft", MB_OK);
    }
}
bool Editor::key(WPARAM key) {
    if ((key == VK_ESCAPE || key == VK_F3) && SendMessageW(owner, EditorFindKey, key, 0))
        return true;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (GetKeyState(VK_MENU) < 0)
        return false;
    if (ctrl && shift && key == 'D') {
        command(64);
        return true;
    }
    if (ctrl && shift && key == 'R') {
        recover();
        return true;
    }
    if (ctrl && shift && key == 'O') {
        outline();
        return true;
    }
    if (ctrl && key == 'H') {
        findReplace(true);
        return true;
    }
    if (ctrl && key == 'V' && !shift && GetFocus() == input) {
        if (pasteImage())
            return true;
        SendMessageW(input, EM_PASTESPECIAL, CF_UNICODETEXT, 0);
        return true;
    }
    if (ctrl && !shift && key == VK_RETURN && GetFocus() == input && canToggleTask()) {
        CHARRANGE selection{};
        SendMessageW(input, EM_EXGETSEL, 0, (LPARAM)&selection);
        auto paragraph = sourceParagraph(input, selection.cpMin);
        if (paragraph) {
            auto &tasks = rendered->tasks;
            auto next = std::lower_bound(tasks.begin(), tasks.end(), (uint32_t)paragraph->cpMin,
                                         [](const TaskAnchor &t, uint32_t pos) { return t.source < pos; });
            if (next != tasks.end() && next->source < (uint32_t)paragraph->cpMax) {
                toggleTask(next->source);
                return true;
            }
        }
    }
    if (!ctrl && key == VK_RETURN && GetFocus() == input) {
        if (shift) {
            // Rich Edit's soft break is not a Markdown line boundary. Keep source
            // paragraphs and fence parsing aligned, without smart list continuation.
            if (ready && !saving && !preview)
                SendMessageW(input, EM_REPLACESEL, TRUE, (LPARAM)L"\r");
            return true;
        }
        if (smartEnter())
            return true;
    }
    if (ctrl && shift) {
        if (key >= '0' && key <= '6') {
            insert(Insert::Heading, (unsigned)(key - '0'));
            return true;
        }
        if (key == '7' || key == '8' || key == '9') {
            command(key == '7' ? 22 : key == '8' ? 21 : 23);
            return true;
        }
        if (key == 'C') {
            insert(Insert::Code);
            return true;
        }
        if (key == 'I') {
            insert(Insert::Image);
            return true;
        }
        if (key == 'K') {
            insert(Insert::InlineCode);
            return true;
        }
        if (key == 'Q') {
            insert(Insert::Quote);
            return true;
        }
        if (key == 'X') {
            insert(Insert::Strike);
            return true;
        }
        if (key == 'L') {
            command(Live);
            return true;
        }
    }
    if (ctrl && key == 'S') {
        save(shift);
        return true;
    }
    if (ctrl && key == 'B') {
        insert(Insert::Bold);
        return true;
    }
    if (ctrl && key == 'I') {
        insert(Insert::Italic);
        return true;
    }
    if (ctrl && key == 'U') {
        insert(Insert::Underline);
        return true;
    }
    if (ctrl && key == 'K') {
        insert(Insert::Link);
        return true;
    }
    if (ctrl && shift && key == 'V') {
        togglePreview();
        return true;
    }
    if (ctrl && key == 'F') {
        find();
        return true;
    }
    if (ctrl && key == 'E') {
        focus();
        return true;
    }
    if (key == VK_ESCAPE) {
        if (preview)
            togglePreview();
        else
            PostMessageW(owner, EditorFinish, 0, 0);
        return true;
    }
    return false;
}
RECT Editor::scrollTrack(HWND window, int axis) const {
    RECT client{}, bounds{};
    GetClientRect(window, &client);
    GetWindowRect(window, &bounds);
    POINT origin{};
    ClientToScreen(window, &origin);
    OffsetRect(&client, origin.x - bounds.left, origin.y - bounds.top);
    if (axis == SB_VERT)
        return {client.right, client.top, bounds.right - bounds.left, client.bottom};
    return {client.left, client.bottom, client.right, bounds.bottom - bounds.top};
}
RECT Editor::scrollThumb(HWND window, int axis) const {
    RECT track = scrollTrack(window, axis);
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS};
    GetScrollInfo(window, axis, &info);
    int length = std::max(0L, axis == SB_VERT ? track.bottom - track.top : track.right - track.left);
    double range = std::max(1., (double)info.nMax - info.nMin + 1);
    int size = std::clamp((int)(info.nPage / range * length), std::min(length, MulDiv(28, dpi, 96)), length);
    int travel = length - size;
    int pos = (int)((info.nPos - info.nMin) / std::max(1., range - info.nPage) * travel);
    int width = std::max(1, MulDiv(6, dpi, 96));
    if (axis == SB_VERT) {
        int left = (track.left + track.right - width) / 2;
        return {left, track.top + pos, left + width, track.top + pos + size};
    }
    int top = (track.top + track.bottom - width) / 2;
    return {track.left + pos, top, track.left + pos + size, top + width};
}
void Editor::updateScrollRegion(HWND window) {
    if (!window || settingScrollRegion)
        return;
    RECT client{}, bounds{};
    GetClientRect(window, &client);
    GetWindowRect(window, &bounds);
    POINT origin{};
    ClientToScreen(window, &origin);
    OffsetRect(&client, origin.x - bounds.left, origin.y - bounds.top);
    auto region = CreateRectRgnIndirect(&client), current = CreateRectRgn(0, 0, 0, 0);
    bool same = GetWindowRgn(window, current) != ERROR && EqualRgn(region, current);
    DeleteObject(current);
    if (same) {
        DeleteObject(region);
        return;
    }
    settingScrollRegion = true;
    if (!SetWindowRgn(window, region, TRUE))
        DeleteObject(region);
    settingScrollRegion = false;
    // Repaint the parent-owned tracks exposed by clipping away the native bars.
    MapWindowPoints(nullptr, panel, (POINT *)&bounds, 2);
    InvalidateRect(panel, &bounds, FALSE);
}
void Editor::paintScrollbars(HWND window, HDC target) const {
    if (!window || (!target && !(GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE)))
        return;
    HDC dc = target ? target : GetDC(panel);
    if (!dc)
        return;
    int saved = SaveDC(dc);
    if (!target) {
        RECT bounds{};
        GetWindowRect(window, &bounds);
        MapWindowPoints(nullptr, panel, (POINT *)&bounds, 2);
        OffsetViewportOrgEx(dc, bounds.left, bounds.top, nullptr);
    }
    auto bg = CreateSolidBrush(nativeColors(dark).background);
    LONG style = GetWindowLongW(window, GWL_STYLE);
    for (int axis : {SB_VERT, SB_HORZ}) {
        if (!(style & (axis == SB_VERT ? WS_VSCROLL : WS_HSCROLL)))
            continue;
        auto track = scrollTrack(window, axis);
        SCROLLBARINFO state{sizeof(state)};
        bool unavailable =
            GetScrollBarInfo(window, axis == SB_VERT ? OBJID_VSCROLL : OBJID_HSCROLL, &state) &&
            (state.rgstate[0] & STATE_SYSTEM_UNAVAILABLE);
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE};
        bool visible =
            !unavailable && GetScrollInfo(window, axis, &info) && info.nMax - info.nMin + 1 > (int)info.nPage;
        auto thumb = scrollThumb(window, axis);
        bool active = scrollWindow == window && scrollAxis == axis;
        RECT bounds{};
        GetWindowRect(window, &bounds);
        MapWindowPoints(nullptr, panel, (POINT *)&bounds, 2);
        std::array<int64_t, 14> key{track.left, track.top,   track.right,  track.bottom, thumb.left,
                                    thumb.top,  thumb.right, thumb.bottom, bounds.left,  bounds.top,
                                    visible,    active,      dark,         dpi};
        auto &cached = paintedScrollbars[(window == input ? 0 : 2) + (axis == SB_VERT ? 0 : 1)];
        bool markers = window == input && axis == SB_VERT && searchResults;
        if (!target && !markers && cached == key)
            continue;
        // Each track is a narrow surface: never expose the erased track before
        // the thumb, including on wheel messages at either scroll boundary.
        ChromePaint buffered(dc, track);
        auto trackDC = buffered.dc();
        if (!target) {
            if (markers)
                cached.reset();
            else
                cached = key;
        }
#ifdef VMD_TESTING
        ++scrollbarPaints;
#endif
        FillRect(trackDC, &track, bg);
        if (!visible)
            continue;
        if (window == input && axis == SB_VERT && searchResults) {
            auto marker = CreateSolidBrush(RGB(231, 181, 75));
            for (auto y : searchMarkerRows) {
                RECT tick{track.left, track.top + y, track.right,
                          track.top + y + std::max(1, MulDiv(2, dpi, 96))};
                FillRect(trackDC, &tick, marker);
            }
            DeleteObject(marker);
            if (searchActiveRow >= 0) {
                int y = track.top + searchActiveRow;
                RECT tick{track.left, y, track.right, y + std::max(2, MulDiv(3, dpi, 96))};
                marker = CreateSolidBrush(RGB(231, 150, 50));
                FillRect(trackDC, &tick, marker);
                DeleteObject(marker);
            }
        }
        auto brush = CreateSolidBrush(active ? (nativeColors(dark).accent) : (nativeColors(dark).muted));
        auto oldBrush = SelectObject(trackDC, brush);
        auto oldPen = SelectObject(trackDC, GetStockObject(NULL_PEN));
        int diameter = std::max(2, MulDiv(6, dpi, 96));
        RoundRect(trackDC, thumb.left, thumb.top, thumb.right, thumb.bottom, diameter, diameter);
        SelectObject(trackDC, oldPen);
        SelectObject(trackDC, oldBrush);
        DeleteObject(brush);
    }
    if ((style & WS_VSCROLL) && (style & WS_HSCROLL)) {
        auto v = scrollTrack(window, SB_VERT), h = scrollTrack(window, SB_HORZ);
        RECT corner{v.left, h.top, v.right, h.bottom};
        FillRect(dc, &corner, bg);
    }
    DeleteObject(bg);
    RestoreDC(dc, saved);
    if (!target)
        ReleaseDC(panel, dc);
    if (window == input && !target) {
        paintLineNumbers();
        paintSplit();
    }
}
void Editor::paintLineNumbers(HDC target) const {
    if (!input || preview || !(GetWindowLongW(input, GWL_STYLE) & WS_VISIBLE))
        return;
    RECT client{};
    GetClientRect(input, &client);
    MapWindowPoints(input, panel, (POINT *)&client, 2);
    RECT gutter{MulDiv(12, dpi, 96), client.top, client.left, client.bottom};
    POINT scroll{};
    SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    std::array<uint64_t, 8> state{revision,
                                  (uint64_t)scroll.y,
                                  (uint64_t)client.left,
                                  (uint64_t)client.top,
                                  (uint64_t)client.right,
                                  (uint64_t)client.bottom,
                                  dpi,
                                  dark};
    // Rich Edit sends paint/timer/scroll messages even at an unchanged boundary.
    // Only a parent paint (exposure) or a changed viewport/text needs presentation.
    if (!target && (paintedLineNumbers == state || !IsWindowVisible(input)))
        return;
    HDC destination = target ? target : GetDC(panel);
    if (!destination)
        return;
    {
        ChromePaint buffered(destination, gutter);
        HDC dc = buffered.dc();
        int saved = SaveDC(dc);
        IntersectClipRect(dc, gutter.left, gutter.top, gutter.right, gutter.bottom);
        FillRect(dc, &gutter, background);
        SelectObject(dc, mono);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, nativeColors(dark).muted);
        Microsoft::WRL::ComPtr<IRichEditOle> ole;
        SendMessageW(input, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
        Microsoft::WRL::ComPtr<ITextDocument> document;
        Microsoft::WRL::ComPtr<ITextRange> range;
        LONG first = (LONG)SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0);
        LONG at = (LONG)SendMessageW(input, EM_LINEINDEX, first, 0);
        if (at >= 0 && ole && SUCCEEDED(ole.As(&document)) && SUCCEEDED(document->Range(at, at, &range))) {
            LONG number = 0, start = 0, end = 0;
            // TOM paragraph indices count hard line breaks, never display wraps.
            if (SUCCEEDED(range->GetIndex(tomParagraph, &number)) &&
                SUCCEEDED(range->Expand(tomParagraph, nullptr))) {
                range->GetStart(&start);
                range->GetEnd(&end);
                TEXTMETRICW metrics{};
                GetTextMetricsW(dc, &metrics);
                for (LONG line = first;; ++line) {
                    LONG offset = (LONG)SendMessageW(input, EM_LINEINDEX, line, 0);
                    if (offset < 0)
                        break;
                    POINTL point{};
                    SendMessageW(input, EM_POSFROMCHAR, (WPARAM)&point, offset);
                    LONG y = client.top + point.y;
                    if (y >= client.bottom)
                        break;
                    if (offset >= end) {
                        ++number;
                        range->SetRange(offset, offset);
                        range->Expand(tomParagraph, nullptr);
                        range->GetStart(&start);
                        range->GetEnd(&end);
                    }
                    if (offset != start)
                        continue;
                    auto label = std::to_wstring(number);
                    RECT row{gutter.left, y, gutter.right - MulDiv(10, dpi, 96), y + metrics.tmHeight};
                    DrawTextW(dc, label.c_str(), (int)label.size(), &row,
                              DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
                }
            }
        }
        RestoreDC(dc, saved);
    }
    if (!target)
        paintedLineNumbers = state;
#ifdef VMD_TESTING
    ++lineNumberPaints;
#endif
    if (!target)
        ReleaseDC(panel, destination);
}
void Editor::dragScrollbar(POINT point) {
    if (!scrollWindow)
        return;
    RECT bounds{};
    GetWindowRect(scrollWindow, &bounds);
    auto track = scrollTrack(scrollWindow, scrollAxis), thumb = scrollThumb(scrollWindow, scrollAxis);
    bool vertical = scrollAxis == SB_VERT;
    int travel = vertical ? track.bottom - track.top - (thumb.bottom - thumb.top)
                          : track.right - track.left - (thumb.right - thumb.left);
    int offset = vertical ? point.y - bounds.top - track.top : point.x - bounds.left - track.left;
    SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE};
    GetScrollInfo(scrollWindow, scrollAxis, &info);
    int maximum = std::max(info.nMin, info.nMax - (int)info.nPage + 1);
    int pos = info.nMin + (int)((double)std::clamp(offset - scrollGrab, 0, std::max(0, travel)) /
                                std::max(1, travel) * (maximum - info.nMin));
    if (scrollWindow == input) {
        POINT source{};
        SendMessageW(input, EM_GETSCROLLPOS, 0, (LPARAM)&source);
        (vertical ? source.y : source.x) = pos;
        SendMessageW(input, EM_SETSCROLLPOS, 0, (LPARAM)&source);
        if (live && synchronized && !syncing)
            PostMessageW(owner, EditorScroll, 0, 0);
    } else
        SendMessageW(scrollWindow, LB_SETTOPINDEX, pos, 0);
    paintScrollbars(scrollWindow);
}
LRESULT CALLBACK Editor::inputProc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
    auto editor = (Editor *)data;
    try {
        bool scrollable = window == editor->input || window == editor->warningList;
        // Owner-drawn buttons paint every pixel in one buffered operation.
        // The native erase would otherwise expose an empty button first.
        if (!scrollable && msg == WM_ERASEBKGND)
            return 1;
        if (scrollable && msg == WM_NCPAINT)
            return 0; // The native non-client area is outside the window region.
        if (window == editor->input && msg == WM_DROPFILES) {
            auto drop = (HDROP)wp;
            wchar_t path[32768]{};
            DragQueryFileW(drop, 0, path, 32768);
            if (editor->addImage(path)) {
                DragFinish(drop);
                return 0;
            }
            return SendMessageW(editor->owner, WM_DROPFILES, wp, lp);
        }
        if (window != editor->input && msg == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            TrackMouseEvent(&track);
            InvalidateRect(window, nullptr, FALSE);
        }
        if (window != editor->input && (msg == WM_MOUSELEAVE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
            InvalidateRect(window, nullptr, FALSE);
        if (msg == WM_KEYDOWN) {
            editor->suppressCharacter = false;
            if (editor->key(wp)) {
                editor->suppressCharacter = true;
                return 0;
            }
            bool ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0;
            if (wp == VK_F1 || wp == VK_F11 || (ctrl && (wp == 'N' || wp == 'O'))) {
                SendMessageW(editor->owner, WM_KEYDOWN, wp, lp);
                return 0;
            }
        }
        if (msg == WM_CHAR && editor->suppressCharacter) {
            editor->suppressCharacter = false;
            return 0;
        }
        if (window == editor->input && msg == WM_PASTE) {
            if (!editor->pasteImage())
                SendMessageW(window, EM_PASTESPECIAL, CF_UNICODETEXT, 0);
            return 0;
        }
        CHARRANGE before{};
        if (window == editor->input && (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_CUT ||
                                        msg == WM_CLEAR || msg == EM_REPLACESEL || msg == EM_PASTESPECIAL)) {
            SendMessageW(window, EM_EXGETSEL, 0, (LPARAM)&before);
            editor->changeFrom = (size_t)std::max(0L, before.cpMin - 1);
            if (msg == WM_KEYDOWN && GetKeyState(VK_CONTROL) < 0 && (wp == 'Z' || wp == 'Y'))
                editor->changeFrom = 0;
            if (msg == WM_CHAR && (wp == 26 || wp == 25))
                editor->changeFrom = 0;
        }
        bool track = window == editor->input && !editor->updating && !editor->localMutation &&
                     (msg == EM_REPLACESEL || msg == EM_PASTESPECIAL || msg == WM_CUT || msg == WM_CLEAR ||
                      (msg == WM_CHAR && (wp >= 32 || wp == 8 || wp == 9 || wp == 13)));
        if (track && msg == WM_CHAR && wp != 8) {
            Microsoft::WRL::ComPtr<IRichEditOle> ole;
            SendMessageW(window, EM_GETOLEINTERFACE, 0, (LPARAM)ole.GetAddressOf());
            Microsoft::WRL::ComPtr<ITextDocument> tom;
            Microsoft::WRL::ComPtr<ITextSelection> selection;
            LONG flags = 0;
            if (!ole || FAILED(ole.As(&tom)) || FAILED(tom->GetSelection(&selection)) ||
                FAILED(selection->GetFlags(&flags)) || (flags & tomSelOvertype))
                track = false;
        }
        uint64_t oldRevision = editor->revision;
        bool priorMutation = editor->localMutation;
        if (track)
            editor->localMutation = true;
        if (window == editor->input && !editor->updating &&
            (track || msg == WM_KEYDOWN || msg == WM_SETTEXT || msg == EM_SETTEXTEX || msg == EM_UNDO ||
             msg == EM_REDO))
            editor->clearFindHighlights();
        auto result = DefSubclassProc(window, msg, wp, lp);
        if (window == editor->input && msg == WM_SETFOCUS)
            SendMessageW(window, EM_HIDESELECTION, FALSE, 0);
        if (window == editor->input && !editor->updating &&
            (msg == WM_VSCROLL || msg == WM_HSCROLL || msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL ||
             msg == WM_SIZE || msg == EM_SETSCROLLPOS || msg == WM_KEYUP))
            editor->paintFindHighlights();
        if (scrollable && (msg == WM_SIZE || msg == WM_STYLECHANGED || msg == WM_WINDOWPOSCHANGED)) {
            editor->updateScrollRegion(window);
            if (window == editor->input)
                editor->projectFindMarkers();
        }
        if (scrollable &&
            (msg == WM_PAINT || msg == WM_TIMER || msg == WM_NCACTIVATE || msg == WM_SETREDRAW ||
             msg == EM_SETREADONLY || msg == WM_WINDOWPOSCHANGED || msg == WM_STYLECHANGED ||
             msg == WM_SIZE || msg == WM_VSCROLL || msg == WM_HSCROLL || msg == WM_MOUSEWHEEL ||
             msg == WM_MOUSEHWHEEL || msg == EM_SETSCROLLPOS || msg == WM_KEYDOWN || msg == WM_CHAR ||
             msg == EM_SCROLLCARET || msg == EM_REPLACESEL || msg == EM_SETTEXTEX || msg == WM_SETTEXT ||
             msg == WM_THEMECHANGED))
            editor->paintScrollbars(window);
        if (scrollable && msg == WM_PRINT && (lp & PRF_NONCLIENT))
            editor->paintScrollbars(window, (HDC)wp);
        if (track) {
            editor->localMutation = priorMutation;
            if (editor->revision != oldRevision) {
                CHARRANGE after;
                SendMessageW(window, EM_EXGETSEL, 0, (LPARAM)&after);
                size_t start = (size_t)before.cpMin;
                if (msg == WM_CHAR && wp == 8 && before.cpMin == before.cpMax)
                    start = (size_t)after.cpMin;
                editor->trackCapture(start, (size_t)before.cpMax, (size_t)after.cpMax);
            }
        }
        editor->changeFrom = SIZE_MAX;
        if (window == editor->input && (msg == WM_MOUSEWHEEL || msg == WM_VSCROLL || msg == WM_KEYUP)) {
            SetTimer(editor->panel, 5, 150, nullptr);
            if (editor->live && editor->synchronized && !editor->syncing)
                PostMessageW(editor->owner, EditorScroll, 0, 0);
        }
        return result;
    } catch (const std::exception &e) {
        editor->changeFrom = SIZE_MAX;
        editor->localMutation = false;
        editor->fullCapture = true;
        themedMessageBox(editor->owner, fromUtf8(e.what()).c_str(), L"Markdown editor", MB_OK | MB_ICONERROR);
        return 0;
    }
}
LRESULT CALLBACK Editor::windowProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    auto editor = (Editor *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        editor = (Editor *)((CREATESTRUCTW *)lp)->lpCreateParams;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)editor);
        editor->panel = window;
    }
    if (!editor)
        return DefWindowProcW(window, msg, wp, lp);
    try {
        return editor->message(msg, wp, lp);
    } catch (const std::exception &e) {
        themedMessageBox(editor->owner, fromUtf8(e.what()).c_str(), L"Edit Markdown", MB_OK | MB_ICONERROR);
        return 0;
    }
}
LRESULT Editor::message(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == findMessage) {
        findAction(((FINDREPLACEW *)lp)->Flags);
        return 0;
    }
    switch (msg) {
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT paint{};
        auto dc = msg == WM_PAINT ? BeginPaint(panel, &paint) : (HDC)wp;
        for (auto window : {input, warningList}) {
            if (!window || !(GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE))
                continue;
            RECT bounds{};
            GetWindowRect(window, &bounds);
            MapWindowPoints(nullptr, panel, (POINT *)&bounds, 2);
            int saved = SaveDC(dc);
            OffsetViewportOrgEx(dc, bounds.left, bounds.top, nullptr);
            paintScrollbars(window, dc);
            RestoreDC(dc, saved);
        }
        paintLineNumbers(dc);
        paintSplit(dc);
        if (msg == WM_PAINT)
            EndPaint(panel, &paint);
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        auto split = splitBounds();
        if (PtInRect(&split, point)) {
            draggingSplit = true;
            SetCapture(panel);
            return 0;
        }
        ClientToScreen(panel, &point);
        for (auto window : {input, warningList}) {
            if (!(GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE))
                continue;
            RECT bounds{};
            GetWindowRect(window, &bounds);
            POINT local{point.x - bounds.left, point.y - bounds.top};
            for (int axis : {SB_VERT, SB_HORZ}) {
                if (!(GetWindowLongW(window, GWL_STYLE) & (axis == SB_VERT ? WS_VSCROLL : WS_HSCROLL)))
                    continue;
                auto track = scrollTrack(window, axis);
                SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE};
                GetScrollInfo(window, axis, &info);
                if (!PtInRect(&track, local) || info.nMax - info.nMin + 1 <= (int)info.nPage)
                    continue;
                SCROLLBARINFO state{sizeof(state)};
                if (GetScrollBarInfo(window, axis == SB_VERT ? OBJID_VSCROLL : OBJID_HSCROLL, &state) &&
                    (state.rgstate[0] & STATE_SYSTEM_UNAVAILABLE))
                    continue;
                scrollWindow = window;
                scrollAxis = axis;
                auto thumb = scrollThumb(window, axis);
                bool vertical = axis == SB_VERT;
                scrollGrab = PtInRect(&thumb, local)
                                 ? (vertical ? local.y - thumb.top : local.x - thumb.left)
                                 : (vertical ? thumb.bottom - thumb.top : thumb.right - thumb.left) / 2;
                SetFocus(window);
                SetCapture(panel);
                dragScrollbar(point);
                return 0;
            }
        }
        break;
    }
    case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(panel, &point);
        auto split = splitBounds();
        if (draggingSplit || PtInRect(&split, point)) {
            RECT r{};
            GetClientRect(panel, &r);
            SetCursor(LoadCursorW(nullptr, r.right >= MulDiv(1000, dpi, 96) ? IDC_SIZEWE : IDC_SIZENS));
            return TRUE;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (draggingSplit) {
            auto previous = splitBounds();
            auto previousMargin = splitMargin();
            RECT r{};
            GetClientRect(panel, &r);
            if (r.right >= MulDiv(1000, dpi, 96))
                splitWidth = std::clamp((double)GET_X_LPARAM(lp) / std::max(1L, r.right), .1, .9);
            else
                splitHeight = std::clamp((double)(GET_Y_LPARAM(lp) - headerHeight()) /
                                             std::max(1L, r.bottom - headerHeight()),
                                         .1, .9);
            auto requested = splitBounds();
            if (EqualRect(&previous, &requested))
                return 0;
            SendMessageW(owner, EditorResizeSplit, 0, 0);
            auto next = splitMargin();
            RECT dirty{};
            UnionRect(&dirty, &previousMargin, &next);
            // Clear the old grip and newly exposed margin, without invalidating
            // the toolbar or exposing an erased source pane between frames.
            InvalidateRect(panel, &dirty, FALSE);
            RedrawWindow(panel, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            return 0;
        }
        if (scrollWindow) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(panel, &point);
            dragScrollbar(point);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if (draggingSplit) {
            draggingSplit = false;
            if (msg != WM_CAPTURECHANGED && GetCapture() == panel)
                ReleaseCapture();
            return 0;
        }
        if (scrollWindow) {
            auto window = scrollWindow;
            scrollWindow = nullptr;
            if (msg != WM_CAPTURECHANGED && GetCapture() == panel)
                ReleaseCapture();
            paintScrollbars(window);
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        if (forwardingScrollWheel)
            return 0;
        POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (auto window : {input, warningList}) {
            RECT bounds{};
            GetWindowRect(window, &bounds);
            if ((GetWindowLongW(window, GWL_STYLE) & WS_VISIBLE) && PtInRect(&bounds, point)) {
                // Controls may bubble an unhandled wheel message back to us.
                forwardingScrollWheel = true;
                auto result = SendMessageW(window, msg, wp, lp);
                forwardingScrollWheel = false;
                return result;
            }
        }
        break;
    }
    case WM_MENUCHAR: {
        // Owner-drawn menus need to supply native first-letter navigation.
        HMENU menu = (HMENU)lp;
        wchar_t character = LOWORD(wp);
        int first = -1, next = -1, highlighted = -1, matches = 0;
        for (int i = 0; i < GetMenuItemCount(menu); ++i) {
            MENUITEMINFOW item{sizeof(item)};
            item.fMask = MIIM_DATA | MIIM_STATE | MIIM_FTYPE;
            GetMenuItemInfoW(menu, i, TRUE, &item);
            if (item.fState & MFS_HILITE)
                highlighted = i;
        }
        for (int i = 0; i < GetMenuItemCount(menu); ++i) {
            MENUITEMINFOW item{sizeof(item)};
            item.fMask = MIIM_DATA | MIIM_STATE | MIIM_FTYPE;
            GetMenuItemInfoW(menu, i, TRUE, &item);
            if (!item.dwItemData || (item.fType & MFT_SEPARATOR) || (item.fState & MFS_DISABLED))
                continue;
            auto &text = *reinterpret_cast<const std::wstring *>(item.dwItemData);
            auto start = text.find_first_not_of(L' ');
            if (start == text.npos ||
                CompareStringOrdinal(text.c_str() + start, 1, &character, 1, TRUE) != CSTR_EQUAL)
                continue;
            if (first < 0)
                first = i;
            if (next < 0 && i > highlighted)
                next = i;
            ++matches;
        }
        if (first >= 0)
            return MAKELRESULT(next >= 0 ? next : first, matches == 1 ? MNC_EXECUTE : MNC_SELECT);
        return MAKELRESULT(0, MNC_IGNORE);
    }
    case WM_MEASUREITEM:
        if (((MEASUREITEMSTRUCT *)lp)->CtlType == ODT_MENU) {
            measureMenu(*(MEASUREITEMSTRUCT *)lp);
            return TRUE;
        }
        break;
    case WM_DRAWITEM: {
        auto &item = *(DRAWITEMSTRUCT *)lp;
        if (item.CtlType == ODT_MENU) {
            drawMenu(item);
            return TRUE;
        }
        RECT r = item.rcItem;
        ChromePaint buffered(item.hDC, r);
        auto dc = buffered.dc();
        POINT point;
        GetCursorPos(&point);
        ScreenToClient(item.hwndItem, &point);
        bool hover = PtInRect(&r, point), pressed = (item.itemState & ODS_SELECTED) != 0;
        auto base = nativeColors(dark).background;
        SetDCBrushColor(dc, base);
        FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
        auto &colors = nativeColors(dark);
        auto fill = pressed ? colors.pressed : hover ? colors.hover : colors.panel;
        auto id = item.CtlID;
        bool active = (id == Source && !preview && !live) || (id == Live && live) ||
                      (id == Preview && preview) || id == Recover || (id == Warnings && expanded);
        if (active && !pressed)
            fill = nativeColors(dark).active;
        if (contrastMode && active)
            fill = GetSysColor(COLOR_HIGHLIGHT);
        auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        auto oldPen = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCBrushColor(dc, fill);
        SetDCPenColor(dc,
                      item.itemState & ODS_FOCUS ? (nativeColors(dark).accent) : (nativeColors(dark).border));
        int radius = MulDiv(8, dpi, 96);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        auto oldFont = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc,
                     item.itemState & ODS_DISABLED ? (nativeColors(dark).muted) : (nativeColors(dark).text));
        if (contrastMode && active)
            SetTextColor(dc, GetSysColor(COLOR_HIGHLIGHTTEXT));
        auto text = id == Warnings ? windowText(item.hwndItem) : std::wstring(labels[id - 1]);
        if (id == BoldAction || id == ItalicAction || id == UnderlineAction) {
            auto &styled = styleFonts[id == BoldAction ? 0 : id == ItalicAction ? 1 : 2];
            if (!styled) {
                LOGFONTW spec{};
                GetObjectW(font, sizeof(spec), &spec);
                spec.lfWeight = id == BoldAction ? FW_BOLD : FW_NORMAL;
                spec.lfItalic = id == ItalicAction;
                spec.lfUnderline = id == UnderlineAction;
                styled = CreateFontIndirectW(&spec);
            }
            if (styled)
                SelectObject(dc, styled);
            text.resize(1);
        }
        DrawTextW(dc, text.c_str(), (int)text.size(), &r,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, oldFont);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == 100 && HIWORD(wp) == EN_CHANGE) {
            changed();
            return 0;
        }
        if (LOWORD(wp) == 100 && HIWORD(wp) == EN_VSCROLL && live && synchronized && !syncing && !updating) {
            PostMessageW(owner, EditorScroll, 0, 0);
            SetTimer(panel, 5, 150, nullptr);
            return 0;
        }
        if (LOWORD(wp) == 101 && HIWORD(wp) == LBN_SELCHANGE) {
            auto at = SendMessageW(warningList, LB_GETCURSEL, 0, 0);
            if (at >= 0 && (size_t)at < diagnostics.size() && !diagnostics[at].omitted &&
                checkedRevision == revision) {
                preview = false;
                refreshModes();
                CHARRANGE range{(LONG)diagnostics[at].offset,
                                (LONG)(diagnostics[at].offset + diagnostics[at].length)};
                SendMessageW(input, EM_EXSETSEL, 0, (LPARAM)&range);
                SendMessageW(input, EM_SCROLLCARET, 0, 0);
                PostMessageW(owner, EditorLayout, 0, 0);
                focus();
            }
            return 0;
        }
        command(LOWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            poll();
            toolsPoll();
        }
        if (wp == 2) {
            KillTimer(panel, 2);
            check();
        }
        if (wp == 3) {
            KillTimer(panel, 3);
            checkpointScheduled = false;
            checkpoint();
        }
        if (wp == 6) {
            KillTimer(panel, 6);
            discoverDrafts();
        }
        if (wp == 5) {
            KillTimer(panel, 5);
            highlight();
        }
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(panel, &r);
        int saved = SaveDC((HDC)wp);
        for (auto window : {input, warningList}) {
            if (!window || !IsWindowVisible(window))
                continue;
            RECT bounds{};
            GetWindowRect(window, &bounds);
            MapWindowPoints(nullptr, panel, (POINT *)&bounds, 2);
            for (int axis : {SB_VERT, SB_HORZ}) {
                auto track = scrollTrack(window, axis);
                OffsetRect(&track, bounds.left, bounds.top);
                ExcludeClipRect((HDC)wp, track.left, track.top, track.right, track.bottom);
            }
        }
        if (input && !preview && IsWindowVisible(input)) {
            RECT client{};
            GetClientRect(input, &client);
            MapWindowPoints(input, panel, (POINT *)&client, 2);
            // The gutter supplies its own buffered background. Never erase
            // its numbers between scroll/layout and the next gutter paint.
            ExcludeClipRect((HDC)wp, MulDiv(12, dpi, 96), client.top, client.left, client.bottom);
        }
        if (background)
            FillRect((HDC)wp, &r, background);
        RestoreDC((HDC)wp, saved);
        return 1;
    }
    case WM_CTLCOLORLISTBOX:
        SetTextColor((HDC)wp, nativeColors(dark).text);
        SetBkColor((HDC)wp, nativeColors(dark).background);
        return (LRESULT)background;
    }
    return DefWindowProcW(panel, msg, wp, lp);
}
#ifdef VMD_TESTING
#include "../tests/editor-window.inl"
#endif
} // namespace vm
