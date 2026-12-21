#pragma once
// Common-control headers require the Windows declarations first.
#include "native-colors.h"
#include <windows.h>

#include <algorithm>
#include <commctrl.h>
#include <commdlg.h>
#include <cstring>
#include <dwmapi.h>
#include <string>
#include <string_view>
#include <uxtheme.h>

namespace vm {
// Only dialog creation installs a thread-local hook; the reader's normal message path stays untouched.
inline thread_local bool dialogDark = false;
inline thread_local bool dialogMessageBox = false;
struct DialogColors {
    bool dark;
    bool messageBox;
    HBRUSH background;
    int primaryButton = 0;
};
inline LRESULT CALLBACK dialogThemeProc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
                                        DWORD_PTR data) {
    auto self = reinterpret_cast<DialogColors *>(data);
    // Insert helpers paint their own rounded controls, retaining the shared title bar theme.
    if (GetPropW(dialog, L"VolturaFieldDialog") &&
        (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT || msg == WM_NOTIFY))
        return DefSubclassProc(dialog, msg, wp, lp);
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
        msg == WM_CTLCOLORBTN || msg == WM_CTLCOLORLISTBOX) {
        SetTextColor((HDC)wp, nativeColors(self->dark).text);
        SetBkColor((HDC)wp, nativeColors(self->dark).background);
        return (LRESULT)self->background;
    }
    if (msg == WM_DRAWITEM) {
        auto item = (DRAWITEMSTRUCT *)lp;
        if (item->CtlType == ODT_LISTBOX || item->CtlType == ODT_COMBOBOX) {
            bool selected = (item->itemState & ODS_SELECTED) != 0;
            auto dc = item->hDC;
            int saved = SaveDC(dc);
            auto bg = selected ? (self->dark ? RGB(48, 65, 90) : RGB(220, 233, 250))
                               : (nativeColors(self->dark).background);
            SetDCBrushColor(dc, bg);
            FillRect(dc, &item->rcItem, (HBRUSH)GetStockObject(DC_BRUSH));
            SetTextColor(dc, nativeColors(self->dark).text);
            SetBkMode(dc, TRANSPARENT);
            if (item->itemID != (UINT)-1) {
                UINT lengthMessage = item->CtlType == ODT_LISTBOX ? LB_GETTEXTLEN : CB_GETLBTEXTLEN;
                UINT textMessage = item->CtlType == ODT_LISTBOX ? LB_GETTEXT : CB_GETLBTEXT;
                auto length = SendMessageW(item->hwndItem, lengthMessage, item->itemID, 0);
                if (length >= 0 && length < 32768) {
                    std::wstring text((size_t)length + 1, L'\0');
                    SendMessageW(item->hwndItem, textMessage, item->itemID, (LPARAM)text.data());
                    auto rect = item->rcItem;
                    int scale = GetDpiForWindow(dialog);
                    rect.left += MulDiv(3, scale, 96);
                    if (item->CtlID == 0x461) { // Native common-dialog folder list (lst2).
                        wchar_t current[32768]{};
                        DWORD count = GetCurrentDirectoryW(32768, current);
                        size_t depth = 0;
                        if (count && count < 32768) {
                            std::wstring_view path(current, count);
                            while (!path.empty() && path.back() == L'\\')
                                path.remove_suffix(1);
                            depth = std::count(path.begin(), path.end(), L'\\');
                        }
                        rect.left += MulDiv((int)(std::min)((size_t)item->itemID, depth + 1) * 8, scale, 96);
                        int icon = MulDiv(12, scale, 96);
                        int top = rect.top + (rect.bottom - rect.top - icon) / 2;
                        SetDCPenColor(dc, self->dark ? RGB(237, 192, 85) : RGB(139, 99, 23));
                        SelectObject(dc, GetStockObject(DC_PEN));
                        SelectObject(dc, GetStockObject(DC_BRUSH));
                        SetDCBrushColor(dc, self->dark ? RGB(110, 85, 35) : RGB(255, 222, 147));
                        Rectangle(dc, rect.left, top, rect.left + icon / 2, top + icon / 3);
                        Rectangle(dc, rect.left, top + icon / 4, rect.left + icon, top + icon);
                        rect.left += icon + MulDiv(4, scale, 96);
                    }
                    DrawTextW(dc, text.c_str(), (int)length, &rect,
                              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
                }
            }
            if ((item->itemState & ODS_FOCUS) && !(item->itemState & ODS_NOFOCUSRECT))
                DrawFocusRect(dc, &item->rcItem);
            RestoreDC(dc, saved);
            return TRUE;
        }
    }
    if (msg == WM_NOTIFY && ((NMHDR *)lp)->code == NM_CUSTOMDRAW) {
        auto draw = (NMCUSTOMDRAW *)lp;
        wchar_t controlClass[32]{};
        GetClassNameW(draw->hdr.hwndFrom, controlClass, 32);
        if (wcscmp(controlClass, L"Button") == 0 && draw->dwDrawStage == CDDS_PREPAINT) {
            HWND button = draw->hdr.hwndFrom;
            auto type = GetWindowLongPtrW(button, GWL_STYLE) & BS_TYPEMASK;
            bool choice = type == BS_AUTOCHECKBOX || type == BS_CHECKBOX || type == BS_AUTORADIOBUTTON ||
                          type == BS_RADIOBUTTON;
            bool radio = type == BS_AUTORADIOBUTTON || type == BS_RADIOBUTTON;
            bool group = type == BS_GROUPBOX;
            bool enabled = IsWindowEnabled(button) != FALSE;
            auto dc = draw->hdc;
            auto rect = draw->rc;
            FillRect(dc, &rect, self->background);
            COLORREF foreground = !enabled ? (self->dark ? RGB(126, 136, 151) : RGB(125, 132, 144))
                                           : (nativeColors(self->dark).text);
            SetTextColor(dc, foreground);
            SetBkMode(dc, TRANSPARENT);
            if (self->messageBox && !choice && !group) {
                // Retain native buttons and dialog navigation; only their surface changes.
                int saved = SaveDC(dc);
                int dpi = GetDpiForWindow(dialog);
                bool primary = GetDlgCtrlID(button) == self->primaryButton;
                bool hot = (draw->uItemState & CDIS_HOT) != 0;
                bool pressed = (draw->uItemState & CDIS_SELECTED) != 0;
                COLORREF footer = self->dark ? RGB(23, 28, 37) : RGB(241, 244, 249);
                COLORREF fill = primary && enabled ? (pressed ? RGB(30, 86, 165)
                                                      : hot   ? RGB(51, 119, 215)
                                                              : RGB(40, 104, 194))
                                                   : (self->dark ? (pressed ? RGB(50, 61, 78)
                                                                    : hot   ? RGB(44, 53, 69)
                                                                            : RGB(32, 39, 51))
                                                                 : (pressed ? RGB(221, 228, 238)
                                                                    : hot   ? RGB(235, 240, 247)
                                                                            : RGB(255, 255, 255)));
                COLORREF border = primary && enabled ? fill
                                  : self->dark       ? RGB(66, 77, 95)
                                                     : RGB(203, 212, 225);
                SelectObject(dc, GetStockObject(DC_BRUSH));
                SetDCBrushColor(dc, footer);
                FillRect(dc, &rect, (HBRUSH)GetStockObject(DC_BRUSH));
                SelectObject(dc, GetStockObject(DC_PEN));
                SetDCPenColor(dc, border);
                SetDCBrushColor(dc, fill);
                int radius = MulDiv(10, dpi, 96);
                RoundRect(dc, rect.left, rect.top, rect.right - 1, rect.bottom - 1, radius, radius);
                SelectObject(dc, (HFONT)SendMessageW(button, WM_GETFONT, 0, 0));
                SetTextColor(dc, primary && enabled ? RGB(255, 255, 255) : foreground);
                wchar_t label[128]{};
                GetWindowTextW(button, label, 128);
                UINT flags = DT_SINGLELINE | DT_VCENTER | DT_CENTER;
                auto state = SendMessageW(button, WM_QUERYUISTATE, 0, 0);
                if (state & UISF_HIDEACCEL)
                    flags |= DT_HIDEPREFIX;
                DrawTextW(dc, label, -1, &rect, flags);
                if ((draw->uItemState & CDIS_FOCUS) && !(state & UISF_HIDEFOCUS)) {
                    int inset = MulDiv(3, dpi, 96);
                    InflateRect(&rect, -inset, -inset);
                    SetDCPenColor(dc, primary      ? RGB(255, 255, 255)
                                      : self->dark ? RGB(122, 177, 255)
                                                   : RGB(40, 104, 194));
                    SelectObject(dc, GetStockObject(NULL_BRUSH));
                    RoundRect(dc, rect.left, rect.top, rect.right - 1, rect.bottom - 1, radius / 2,
                              radius / 2);
                }
                RestoreDC(dc, saved);
                return CDRF_SKIPDEFAULT;
            }
            auto oldFont = SelectObject(dc, (HFONT)SendMessageW(button, WM_GETFONT, 0, 0));
            auto pen = CreatePen(PS_SOLID, 1, foreground);
            auto oldPen = SelectObject(dc, pen);
            auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            UINT flags = DT_SINGLELINE | DT_VCENTER | DT_CENTER;
            if (SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEACCEL)
                flags |= DT_HIDEPREFIX;
            if (choice) {
                int size = MulDiv(13, GetDpiForWindow(dialog), 96);
                RECT mark{rect.left + 1, (rect.bottom - size) / 2, rect.left + 1 + size,
                          (rect.bottom + size) / 2};
                if (radio)
                    Ellipse(dc, mark.left, mark.top, mark.right, mark.bottom);
                else
                    Rectangle(dc, mark.left, mark.top, mark.right, mark.bottom);
                if (SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED) {
                    if (radio) {
                        SelectObject(dc, GetStockObject(DC_BRUSH));
                        SetDCBrushColor(dc, foreground);
                        InflateRect(&mark, -size / 3, -size / 3);
                        Ellipse(dc, mark.left, mark.top, mark.right, mark.bottom);
                    } else {
                        MoveToEx(dc, mark.left + 2, mark.top + size / 2, nullptr);
                        LineTo(dc, mark.left + size / 2, mark.bottom - 3);
                        LineTo(dc, mark.right - 2, mark.top + 2);
                    }
                }
                rect.left = mark.right + MulDiv(5, GetDpiForWindow(dialog), 96);
                flags = (flags & ~DT_CENTER) | DT_LEFT;
            } else {
                if (group)
                    rect.top += MulDiv(6, GetDpiForWindow(dialog), 96);
                Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
                if (group) {
                    rect.left += MulDiv(8, GetDpiForWindow(dialog), 96);
                    rect.top = draw->rc.top;
                    SetBkMode(dc, OPAQUE);
                    SetBkColor(dc, nativeColors(self->dark).background);
                    flags = (flags & ~(DT_CENTER | DT_VCENTER)) | DT_LEFT;
                } else if (draw->uItemState & CDIS_SELECTED)
                    OffsetRect(&rect, 1, 1);
            }
            int length = GetWindowTextLengthW(button);
            std::wstring text((size_t)length + 1, L'\0');
            GetWindowTextW(button, text.data(), length + 1);
            text.resize(length);
            DrawTextW(dc, text.c_str(), (int)text.size(), &rect, flags);
            if ((draw->uItemState & CDIS_FOCUS) &&
                !(SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
                InflateRect(&rect, -3, -3);
                DrawFocusRect(dc, &rect);
            }
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            SelectObject(dc, oldFont);
            DeleteObject(pen);
            return CDRF_SKIPDEFAULT;
        }
    }
    if (self->messageBox && (msg == WM_PAINT || msg == WM_PRINTCLIENT)) {
        auto result = DefSubclassProc(dialog, msg, wp, lp);
        HDC dc = msg == WM_PRINTCLIENT ? (HDC)wp : GetDC(dialog);
        int saved = SaveDC(dc);
        RECT footer{};
        GetClientRect(dialog, &footer);
        int top = footer.bottom;
        for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            if (!IsWindowVisible(child))
                continue;
            RECT rect{};
            GetWindowRect(child, &rect);
            MapWindowPoints(nullptr, dialog, (POINT *)&rect, 2);
            wchar_t name[32]{};
            GetClassNameW(child, name, 32);
            if (wcscmp(name, L"Button") == 0)
                top = (std::min)(top, (int)rect.top);
            ExcludeClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
        }
        footer.top = (std::max)(0, top - MulDiv(10, GetDpiForWindow(dialog), 96));
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, self->dark ? RGB(23, 28, 37) : RGB(241, 244, 249));
        FillRect(dc, &footer, (HBRUSH)GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, self->dark ? RGB(42, 50, 64) : RGB(222, 228, 237));
        MoveToEx(dc, footer.left, footer.top, nullptr);
        LineTo(dc, footer.right, footer.top);
        RestoreDC(dc, saved);
        if (msg == WM_PAINT)
            ReleaseDC(dialog, dc);
        return result;
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(dialog, dialogThemeProc, id);
        RemovePropW(dialog, L"VolturaDialogColors");
        DeleteObject(self->background);
        delete self;
    }
    return DefSubclassProc(dialog, msg, wp, lp);
}

inline LRESULT CALLBACK dialogGroupProc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        auto colors = (DialogColors *)GetPropW(GetParent(window), L"VolturaDialogColors");
        if (!colors)
            return DefSubclassProc(window, msg, wp, lp);
        PAINTSTRUCT paint{};
        HDC dc = msg == WM_PAINT ? BeginPaint(window, &paint) : (HDC)wp;
        int saved = SaveDC(dc);
        RECT rect{};
        GetClientRect(window, &rect);
        FillRect(dc, &rect, colors->background);
        auto foreground = nativeColors(colors->dark).text;
        SetTextColor(dc, foreground);
        SetBkColor(dc, nativeColors(colors->dark).background);
        SelectObject(dc, (HFONT)SendMessageW(window, WM_GETFONT, 0, 0));
        auto pen = CreatePen(PS_SOLID, 1, foreground);
        SelectObject(dc, pen);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        int gap = MulDiv(8, GetDpiForWindow(window), 96);
        Rectangle(dc, rect.left, rect.top + gap, rect.right, rect.bottom);
        int length = GetWindowTextLengthW(window);
        std::wstring text((size_t)length + 1, L'\0');
        GetWindowTextW(window, text.data(), length + 1);
        rect.left += gap;
        DrawTextW(dc, text.c_str(), length, &rect, DT_SINGLELINE | DT_LEFT);
        RestoreDC(dc, saved);
        DeleteObject(pen);
        if (msg == WM_PAINT)
            EndPaint(window, &paint);
        return 0;
    }
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(window, dialogGroupProc, id);
    return DefSubclassProc(window, msg, wp, lp);
}
inline LRESULT CALLBACK dialogSpinProc(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        HWND parent = GetParent(window);
        DialogColors *colors = nullptr;
        while (parent && !(colors = (DialogColors *)GetPropW(parent, L"VolturaDialogColors")))
            parent = GetParent(parent);
        if (!colors)
            return DefSubclassProc(window, msg, wp, lp);
        PAINTSTRUCT paint{};
        HDC dc = msg == WM_PAINT ? BeginPaint(window, &paint) : (HDC)wp;
        int saved = SaveDC(dc);
        RECT rect{};
        GetClientRect(window, &rect);
        auto foreground = nativeColors(colors->dark).text;
        FillRect(dc, &rect, colors->background);
        SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, foreground);
        SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
        int middle = (rect.top + rect.bottom) / 2;
        MoveToEx(dc, rect.left, middle, nullptr);
        LineTo(dc, rect.right, middle);
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, foreground);
        int x = (rect.left + rect.right) / 2, size = MulDiv(3, GetDpiForWindow(window), 96);
        int y = middle / 2;
        POINT up[] = {{x, y - size}, {x - size, y + size}, {x + size, y + size}};
        Polygon(dc, up, 3);
        y = (middle + rect.bottom) / 2;
        POINT down[] = {{x, y + size}, {x - size, y - size}, {x + size, y - size}};
        Polygon(dc, down, 3);
        RestoreDC(dc, saved);
        if (msg == WM_PAINT)
            EndPaint(window, &paint);
        return 0;
    }
    if (msg == WM_NCDESTROY)
        RemoveWindowSubclass(window, dialogSpinProc, id);
    return DefSubclassProc(window, msg, wp, lp);
}
inline void themeDialog(HWND dialog, bool dark, bool messageBox = false) {
    auto colors = (DialogColors *)GetPropW(dialog, L"VolturaDialogColors");
    if (contrastMode && !colors)
        return; // Windows owns the native dialog colors in contrast themes.
    if (!colors) {
        colors = new DialogColors{};
        if (!SetWindowSubclass(dialog, dialogThemeProc, 1, (DWORD_PTR)colors)) {
            delete colors;
            return;
        }
        SetPropW(dialog, L"VolturaDialogColors", colors);
    }
    colors->dark = dark;
    bool onlyMessageControls = true, hasStatic = false;
    for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t name[32]{};
        GetClassNameW(child, name, 32);
        hasStatic = hasStatic || wcscmp(name, L"Static") == 0;
        if (wcscmp(name, L"Static") != 0 && wcscmp(name, L"Button") != 0)
            onlyMessageControls = false;
    }
    // Include validation and overwrite message boxes created internally by Windows.
    colors->messageBox = messageBox || (onlyMessageControls && hasStatic);
    if (colors->messageBox && !colors->primaryButton) {
        auto defaultButton = SendMessageW(dialog, DM_GETDEFID, 0, 0);
        colors->primaryButton = HIWORD(defaultButton) == DC_HASDEFID ? LOWORD(defaultButton) : IDOK;
    }
    if (colors->background)
        DeleteObject(colors->background);
    colors->background = CreateSolidBrush(nativeColors(dark).background);
    BOOL night = dark;
    DwmSetWindowAttribute(dialog, 20, &night, sizeof(night));
    COLORREF caption = nativeColors(dark).background;
    DwmSetWindowAttribute(dialog, 35, &caption, sizeof(caption));
    EnumChildWindows(
        dialog,
        [](HWND child, LPARAM night) -> BOOL {
            wchar_t name[64]{};
            GetClassNameW(child, name, 64);
            if (wcscmp(name, L"#32770") == 0)
                themeDialog(child, night != 0);
            if (wcscmp(name, L"Button") == 0 &&
                (GetWindowLongPtrW(child, GWL_STYLE) & BS_TYPEMASK) == BS_GROUPBOX)
                SetWindowSubclass(child, dialogGroupProc, 1, 0);
            if (wcscmp(name, UPDOWN_CLASSW) == 0)
                SetWindowSubclass(child, dialogSpinProc, 1, 0);
            // Keep visual styles on buttons so they continue to send NM_CUSTOMDRAW.
            if (wcscmp(name, L"Button") == 0 || wcscmp(name, L"Edit") == 0 ||
                wcscmp(name, L"ComboBox") == 0 || wcscmp(name, L"ListBox") == 0)
                SetWindowTheme(
                    child,
                    wcscmp(name, L"Edit") == 0
                        ? L""
                        : (night ? (wcscmp(name, L"ComboBox") == 0 ? L"DarkMode_CFD" : L"DarkMode_Explorer")
                                 : L"Explorer"),
                    nullptr);
            if (wcscmp(name, WC_LISTVIEWW) == 0) {
                ListView_SetBkColor(child, nativeColors(night != 0).background);
                ListView_SetTextBkColor(child, nativeColors(night != 0).background);
                ListView_SetTextColor(child, nativeColors(night != 0).text);
            }
            return TRUE;
        },
        dark);
    RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}
class DialogThemeScope {
    HHOOK hook;
    bool previousMessageBox;
    static LRESULT CALLBACK created(int code, WPARAM wp, LPARAM lp) {
        if (code == HCBT_ACTIVATE) {
            wchar_t name[32]{};
            GetClassNameW((HWND)wp, name, 32);
            if (wcscmp(name, L"#32770") == 0)
                themeDialog((HWND)wp, dialogDark, dialogMessageBox);
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

  public:
    explicit DialogThemeScope(bool messageBox = false) : previousMessageBox(dialogMessageBox) {
        dialogMessageBox = messageBox;
        hook = SetWindowsHookExW(WH_CBT, created, nullptr, GetCurrentThreadId());
    }
    ~DialogThemeScope() {
        if (hook)
            UnhookWindowsHookEx(hook);
        dialogMessageBox = previousMessageBox;
    }
    DialogThemeScope(const DialogThemeScope &) = delete;
    DialogThemeScope &operator=(const DialogThemeScope &) = delete;
};
inline int themedMessageBox(HWND owner, LPCWSTR text, LPCWSTR title, UINT flags) {
    DialogThemeScope theme(true);
    return MessageBoxW(owner, text, title, flags);
}
inline UINT_PTR CALLBACK nativeDialogHook(HWND, UINT, WPARAM, LPARAM) {
    return 0;
}
inline UINT_PTR CALLBACK printDialogHook(HWND dialog, UINT message, WPARAM, LPARAM) {
    if (message == WM_INITDIALOG)
        SetDlgItemTextW(dialog, IDOK, L"&Print");
    return 0;
}
#ifdef VMD_TESTING
inline void selectPdfTestPrinter(PRINTDLGW &dialog) {
    wchar_t enabled[2]{};
    if (dialog.hDevNames || GetEnvironmentVariableW(L"VMD_TEST_PRINT_TO_PDF", enabled, 2) != 1 ||
        enabled[0] != L'1')
        return;
    // Select only this test process's printer. Do not change the Windows default
    // or contact an unavailable physical printer during isolated GUI checks.
    constexpr wchar_t names[] = L"WINSPOOL\0Microsoft Print to PDF\0PORTPROMPT:\0";
    dialog.hDevNames = GlobalAlloc(GHND, sizeof(DEVNAMES) + sizeof(names));
    if (!dialog.hDevNames)
        return;
    auto dev = (DEVNAMES *)GlobalLock(dialog.hDevNames);
    dev->wDriverOffset = sizeof(DEVNAMES) / sizeof(wchar_t);
    dev->wDeviceOffset = dev->wDriverOffset + (WORD)(sizeof(L"WINSPOOL") / sizeof(wchar_t));
    dev->wOutputOffset = dev->wDeviceOffset + (WORD)(sizeof(L"Microsoft Print to PDF") / sizeof(wchar_t));
    memcpy((wchar_t *)dev + dev->wDriverOffset, names, sizeof(names));
    GlobalUnlock(dialog.hDevNames);
}
#endif
inline BOOL themedPrint(PRINTDLGW *dialog) {
#ifdef VMD_TESTING
    selectPdfTestPrinter(*dialog);
#endif
    auto printHook = dialog->lpfnPrintHook, setupHook = dialog->lpfnSetupHook;
    DWORD previousFlags = dialog->Flags;
    dialog->Flags |= PD_ENABLEPRINTHOOK | PD_ENABLESETUPHOOK;
    dialog->lpfnPrintHook = printDialogHook;
    dialog->lpfnSetupHook = nativeDialogHook;
    DialogThemeScope theme;
    BOOL result = PrintDlgW(dialog);
    constexpr DWORD changedFlags = PD_ENABLEPRINTHOOK | PD_ENABLESETUPHOOK;
    dialog->Flags = (dialog->Flags & ~changedFlags) | (previousFlags & changedFlags);
    dialog->lpfnPrintHook = printHook;
    dialog->lpfnSetupHook = setupHook;
    if (!result) {
        if (dialog->hDevNames)
            GlobalFree(dialog->hDevNames);
        if (dialog->hDevMode)
            GlobalFree(dialog->hDevMode);
        dialog->hDevNames = dialog->hDevMode = nullptr;
    }
    return result;
}
} // namespace vm
