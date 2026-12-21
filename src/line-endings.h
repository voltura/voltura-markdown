#pragma once
#include <algorithm>
#include <string_view>

namespace vm {
struct LineEndings {
    size_t crlf = 0, lf = 0, cr = 0;
    explicit LineEndings(std::wstring_view text) {
        for (size_t i = 0; i < text.size(); ++i)
            if (text[i] == L'\r') {
                if (i + 1 < text.size() && text[i + 1] == L'\n') {
                    ++crlf;
                    ++i;
                } else
                    ++cr;
            } else if (text[i] == L'\n')
                ++lf;
    }
    bool mixed() const {
        return (crlf > 0) + (lf > 0) + (cr > 0) > 1;
    }
    std::wstring_view preferred() const {
        return crlf >= std::max(lf, cr) ? L"\r\n" : lf >= cr ? L"\n" : L"\r";
    }
    const wchar_t *label() const {
        if (mixed())
            return L"Mixed";
        return crlf ? L"CRLF" : cr ? L"CR" : lf ? L"LF" : L"None";
    }
};
} // namespace vm
