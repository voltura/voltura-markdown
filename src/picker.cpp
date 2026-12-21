#include "picker.h"
#include "dialog-theme.h"
#include <algorithm>
#include <string>
#include <vector>

namespace vm {
namespace {
constexpr int Filter = 210, Results = 211, Detail = 212;
struct Picker {
    const wchar_t *title, *action;
    const PickerSource &item;
    size_t count, initial;
    HWND dialog = nullptr, list = nullptr;
    HFONT font = nullptr;
    std::wstring query;
    std::vector<uint32_t> matches;
    size_t scanned = 0;
    ~Picker() {
        if (font)
            DeleteObject(font);
    }
    int rows() const {
        return (int)(query.empty() ? count : matches.size());
    }
    size_t index(int row) const {
        return query.empty() ? (size_t)row : matches[row];
    }
    void describe() {
        int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        bool valid = row >= 0 && row < rows();
        EnableWindow(GetDlgItem(dialog, IDOK), valid);
        std::wstring detail;
        if (valid) {
            auto result = item(index(row));
            detail = result.description.empty() ? result.label : result.description;
        } else
            detail = scanned < count ? L"Searching…" : L"No matches";
        SetDlgItemTextW(dialog, Detail, detail.c_str());
    }
    void select(int row) {
        if (rows()) {
            row = std::clamp(row, 0, rows() - 1);
            ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(list, row, FALSE);
        }
        describe();
    }
    bool contains(std::wstring_view value) const {
        return !value.empty() && FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | NORM_IGNORECASE,
                                                 value.data(), (int)value.size(), query.data(),
                                                 (int)query.size(), nullptr, nullptr, nullptr, 0) >= 0;
    }
    void scan() {
        int before = rows();
        // Keep typing, cancellation and arrow navigation responsive even on
        // generated files containing hundreds of thousands of headings.
        auto start = GetTickCount64();
        while (scanned < count) {
            auto row = item(scanned);
            if (contains(row.label) || contains(row.description))
                matches.push_back((uint32_t)scanned);
            if (++scanned % 256 == 0 && GetTickCount64() - start >= 8)
                break;
        }
        if (scanned >= count)
            KillTimer(dialog, 1);
        else
            SetTimer(dialog, 1, 16, nullptr);
        if (rows() != before) {
            ListView_SetItemCountEx(list, rows(), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
            if (!before)
                select(0);
        } else if (!before)
            describe();
    }
    void filter() {
        KillTimer(dialog, 1);
        wchar_t value[257]{};
        GetDlgItemTextW(dialog, Filter, value, (int)std::size(value));
        ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        query = value;
        matches.clear();
        scanned = query.empty() ? count : 0;
        ListView_SetItemCount(list, rows());
        if (query.empty())
            select((int)initial);
        else
            scan();
    }
    static LRESULT CALLBACK filterKeys(HWND edit, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
        auto &self = *reinterpret_cast<Picker *>(data);
        if (msg == WM_KEYDOWN && (wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR || wp == VK_NEXT)) {
            int move = (wp == VK_UP || wp == VK_PRIOR) ? -1 : 1;
            if (wp == VK_PRIOR || wp == VK_NEXT)
                move *= std::max(1, ListView_GetCountPerPage(self.list));
            self.select(ListView_GetNextItem(self.list, -1, LVNI_SELECTED) + move);
            return 0;
        }
        return DefSubclassProc(edit, msg, wp, lp);
    }
    void create(HWND window) {
        dialog = window;
        SetWindowTextW(dialog, title);
        int dpi = GetDpiForWindow(dialog);
        auto px = [dpi](int n) { return MulDiv(n, dpi, 96); };
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromWindow(dialog, MONITOR_DEFAULTTONEAREST), &monitor);
        auto &work = monitor.rcWork;
        int w = std::min<int>(px(540), work.right - work.left);
        int h = std::min<int>(px(440), work.bottom - work.top);
        RECT parent{};
        GetWindowRect(GetParent(dialog), &parent);
        int x = std::clamp((parent.left + parent.right - w) / 2, work.left, work.right - w);
        int y = std::clamp((parent.top + parent.bottom - h) / 2, work.top, work.bottom - h);
        SetWindowPos(dialog, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        RECT r{};
        GetClientRect(dialog, &r);
        font =
            CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        auto add = [&](LPCWSTR type, LPCWSTR name, DWORD style, int id, int left, int top, int width,
                       int height) {
            HWND control =
                CreateWindowExW(0, type, name, WS_CHILD | WS_VISIBLE | style, left, top, width, height,
                                dialog, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
            SendMessageW(control, WM_SETFONT, (WPARAM)font, FALSE);
            return control;
        };
        int width = r.right - px(32);
        add(L"STATIC", L"&Filter", SS_LEFT, 213, px(16), px(18), px(52), px(24));
        HWND edit = add(L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, Filter, px(68), px(14),
                        width - px(52), px(26));
        SendMessageW(edit, EM_SETLIMITTEXT, 256, 0);
        SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(6), px(6)));
        SetWindowSubclass(edit, filterKeys, 1, (DWORD_PTR)this);
        list = add(WC_LISTVIEWW, title,
                   WS_TABSTOP | WS_BORDER | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL |
                       LVS_SHOWSELALWAYS | LVS_OWNERDATA,
                   Results, px(16), px(52), width, std::max(1L, r.bottom - px(162)));
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW column{LVCF_WIDTH};
        column.cx = width - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi) - px(6);
        ListView_InsertColumn(list, 0, &column);
        add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, Detail, px(16), r.bottom - px(101), width,
            px(44));
        add(L"BUTTON", action, WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, r.right - px(214), r.bottom - px(46),
            px(94), px(32));
        add(L"BUTTON", L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL, r.right - px(110), r.bottom - px(46),
            px(94), px(32));
        SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
        filter();
        SetFocus(edit);
    }
};
INT_PTR CALLBACK dialogProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    auto state = reinterpret_cast<Picker *>(GetWindowLongPtrW(window, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            SetWindowLongPtrW(window, DWLP_USER, lp);
            reinterpret_cast<Picker *>(lp)->create(window);
            return FALSE;
        }
        if (!state)
            return FALSE;
        if (msg == WM_TIMER && wp == 1) {
            if (!state->query.empty())
                state->scan();
            return TRUE;
        }
        if (msg == WM_NOTIFY && ((NMHDR *)lp)->idFrom == Results) {
            auto code = ((NMHDR *)lp)->code;
            if (code == LVN_GETDISPINFOW) {
                auto &out = ((NMLVDISPINFOW *)lp)->item;
                if ((out.mask & LVIF_TEXT) && out.iItem >= 0 && out.iItem < state->rows()) {
                    auto row = state->item(state->index(out.iItem));
                    std::wstring label(row.level ? 2 * (row.level - 1) : 0, L' ');
                    if (row.level)
                        label += L"H" + std::to_wstring(row.level) + L"   ";
                    label.append(row.label.substr(0, 512));
                    std::replace(label.begin(), label.end(), L'\n', L' ');
                    wcsncpy_s(out.pszText, out.cchTextMax, label.c_str(), _TRUNCATE);
                }
            } else if (code == LVN_ITEMCHANGED)
                state->describe();
            else if (code == NM_DBLCLK || code == NM_RETURN)
                SendMessageW(window, WM_COMMAND, IDOK, 0);
        }
        if (msg == WM_COMMAND) {
            if (LOWORD(wp) == Filter && HIWORD(wp) == EN_CHANGE && state->list)
                state->filter();
            if (LOWORD(wp) == IDOK) {
                int row = ListView_GetNextItem(state->list, -1, LVNI_SELECTED);
                if (row >= 0 && row < state->rows())
                    EndDialog(window, state->index(row) + 1);
                return TRUE;
            }
            if (LOWORD(wp) == IDCANCEL) {
                EndDialog(window, 0);
                return TRUE;
            }
        }
    } catch (...) {
        EndDialog(window, 0);
    }
    return FALSE;
}
} // namespace

std::optional<size_t> chooseItem(HWND owner, const wchar_t *title, const wchar_t *action, size_t count,
                                 const PickerSource &source, size_t current) {
    if (!count)
        return {};
    INITCOMMONCONTROLSEX init{sizeof(init), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&init);
    struct alignas(DWORD) Template {
        DLGTEMPLATE dialog;
        WORD menu, cls, name;
    } layout{};
    layout.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME;
    Picker picker{title, action, source, count, current};
    DialogThemeScope theme;
    auto answer = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, dialogProc,
                                          (LPARAM)&picker);
    return answer > 0 ? std::optional<size_t>(answer - 1) : std::nullopt;
}
} // namespace vm
