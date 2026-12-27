#pragma once
#include <bit>
#include <cwctype>
#include <icu.h>
#include <string_view>
#include <windows.h>

namespace vm {
enum class WordPart { Other, LetterOrDigit, Mark };

// Win32 classifies the two halves of supplementary characters separately.
// Resolve the system Unicode classifier only on the first such character.
inline WordPart supplementaryWordPart(wchar_t high, wchar_t low) {
    static const auto category = [] {
        auto module = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module)
            module = LoadLibraryExW(L"icuuc.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return std::bit_cast<decltype(&u_charType)>(module ? GetProcAddress(module, "u_charType")
                                                           : FARPROC{});
    }();
    if (category) {
        auto type = category(0x10000 + ((high - 0xd800) << 10) + low - 0xdc00);
        if ((type >= U_UPPERCASE_LETTER && type <= U_OTHER_LETTER) || type == U_DECIMAL_DIGIT_NUMBER)
            return WordPart::LetterOrDigit;
        if (type >= U_NON_SPACING_MARK && type <= U_COMBINING_SPACING_MARK)
            return WordPart::Mark;
    }
    return WordPart::Other;
}
inline WordPart wordPart(std::wstring_view text, size_t i) {
    auto c = text[i];
    if (c < 128)
        return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')
                   ? WordPart::LetterOrDigit
                   : WordPart::Other;
    if (IS_HIGH_SURROGATE(c) && i + 1 < text.size() && IS_LOW_SURROGATE(text[i + 1]))
        return supplementaryWordPart(c, text[i + 1]);
    if (IS_LOW_SURROGATE(c) && i && IS_HIGH_SURROGATE(text[i - 1]))
        return supplementaryWordPart(text[i - 1], c);
    WORD type = 0;
    GetStringTypeW(CT_CTYPE1, &c, 1, &type);
    if (type & (C1_ALPHA | C1_DIGIT))
        return WordPart::LetterOrDigit;
    GetStringTypeW(CT_CTYPE3, &c, 1, &type);
    return type & (C3_NONSPACING | C3_VOWELMARK) ? WordPart::Mark : WordPart::Other;
}
} // namespace vm
