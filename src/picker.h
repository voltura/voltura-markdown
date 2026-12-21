#pragma once
#include <functional>
#include <optional>
#include <string_view>
#include <windows.h>

namespace vm {
struct PickerItem {
    std::wstring_view label;
    std::wstring_view description;
    unsigned level = 0;
};
// Items borrow strings from a snapshot held by the caller for the modal session.
using PickerSource = std::function<PickerItem(size_t)>;
std::optional<size_t> chooseItem(HWND owner, const wchar_t *title, const wchar_t *action, size_t count,
                                 const PickerSource &source, size_t current = 0);
} // namespace vm
