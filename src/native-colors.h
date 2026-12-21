#pragma once
#include <windows.h>

namespace vm {
struct NativeColors {
    COLORREF background, text, muted, panel, border, accent, code;
    COLORREF hover, pressed, active, disabled, keycap, keyBorder;
    COLORREF icon, iconDisabled, iconPressed, match, currentMatch;
};

inline constexpr NativeColors darkColors{
    RGB(16, 19, 25),    RGB(229, 233, 240), RGB(146, 158, 175), RGB(28, 34, 45),    RGB(48, 58, 73),
    RGB(144, 185, 255), RGB(24, 30, 40),    RGB(46, 59, 78),    RGB(48, 65, 90),    RGB(44, 65, 98),
    RGB(108, 119, 136), RGB(36, 44, 57),    RGB(71, 83, 101),   RGB(210, 221, 238), RGB(91, 101, 116),
    RGB(63, 82, 112),   RGB(89, 72, 30),    RGB(140, 85, 24)};
inline constexpr NativeColors lightColors{
    RGB(250, 251, 253), RGB(32, 41, 56),    RGB(102, 117, 138), RGB(255, 255, 255), RGB(220, 226, 235),
    RGB(39, 95, 199),   RGB(240, 243, 248), RGB(230, 237, 250), RGB(209, 223, 248), RGB(215, 231, 253),
    RGB(148, 157, 170), RGB(245, 247, 250), RGB(190, 199, 212), RGB(57, 75, 98),    RGB(153, 161, 173),
    RGB(209, 223, 248), RGB(255, 233, 151), RGB(255, 182, 75)};

inline COLORREF tint(COLORREF base, COLORREF foreground, int percent) {
    auto channel = [percent](int a, int b) { return (a * (100 - percent) + b * percent) / 100; };
    return RGB(channel(GetRValue(base), GetRValue(foreground)),
               channel(GetGValue(base), GetGValue(foreground)),
               channel(GetBValue(base), GetBValue(foreground)));
}

inline NativeColors contrastPalette(COLORREF base, COLORREF ink, COLORREF link, COLORREF disabled) {
    auto hover = tint(base, ink, 12), active = tint(base, ink, 24);
    return {base,   ink,      ink,  base, ink, link,     base,   hover, active,
            active, disabled, base, ink,  ink, disabled, active, hover, active};
}

// Refresh only on theme changes. A viewport paint never queries system settings.
inline thread_local bool contrastMode = false;
inline thread_local NativeColors systemColors{};
inline void refreshContrast() {
    HIGHCONTRASTW settings{sizeof(settings)};
    contrastMode = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
                   (settings.dwFlags & HCF_HIGHCONTRASTON);
    if (contrastMode)
        systemColors = contrastPalette(GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT),
                                       GetSysColor(COLOR_HOTLIGHT), GetSysColor(COLOR_GRAYTEXT));
}
inline const NativeColors &nativeColors(bool dark) {
    return contrastMode ? systemColors : dark ? darkColors : lightColors;
}
} // namespace vm
