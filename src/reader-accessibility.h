#pragma once
#include "document.h"
#include <utility>

namespace vm {
struct AccessibleFrame {
    std::shared_ptr<const Document> document;
    std::wstring_view text;
    const Blocks *blocks = nullptr;
    uint32_t anchor = 0, caret = 0;
    bool source = false;
};
class DocumentProvider;
// All callbacks run on the window's COM STA. The provider holds a non-owning
// pointer only until WM_DESTROY. Old ranges never retain a previous document.
struct ReaderAccessibility {
    virtual AccessibleFrame accessibleFrame() = 0;
    virtual std::pair<uint32_t, uint32_t> visibleText() = 0;
    virtual uint32_t textAtPoint(POINT screen) = 0;
    virtual void selectText(uint32_t begin, uint32_t end) = 0;
    virtual void showText(uint32_t at, bool alignTop) = 0;
    virtual std::vector<double> textBounds(uint32_t from, uint32_t to) = 0;
    LRESULT accessibilityObject(HWND canvas, WPARAM wp, LPARAM lp);
    void disconnectAccessibility(HWND canvas);
    void notifyAccessibility();
    bool hasAccessibility() const {
        return provider != nullptr;
    }

  private:
    DocumentProvider *provider = nullptr;
};
} // namespace vm
