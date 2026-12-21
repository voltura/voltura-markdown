#include "reader-accessibility.h"
#include <algorithm>
#include <cwctype>
#include <ole2.h>
#include <uiautomation.h>
#include <wrl/implements.h>

namespace vm {
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Flags = RuntimeClassFlags<ClassicCom>;

namespace {
HRESULT integer(VARIANT *value, LONG number) {
    value->vt = VT_I4;
    value->lVal = number;
    return S_OK;
}
HRESULT boolean(VARIANT *value, bool state) {
    value->vt = VT_BOOL;
    value->boolVal = state ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}
HRESULT stringValue(VARIANT *value, std::wstring_view text) {
    value->vt = VT_BSTR;
    value->bstrVal = SysAllocStringLen(text.data(), (UINT)text.size());
    return value->bstrVal ? S_OK : E_OUTOFMEMORY;
}
HRESULT reserved(VARIANT *value, bool mixed) {
    value->vt = VT_UNKNOWN;
    return mixed ? UiaGetReservedMixedAttributeValue(&value->punkVal)
                 : UiaGetReservedNotSupportedValue(&value->punkVal);
}
HRESULT arrayWith(IUnknown *element, SAFEARRAY **result) {
    *result = SafeArrayCreateVector(VT_UNKNOWN, 0, element ? 1 : 0);
    if (!*result)
        return E_OUTOFMEMORY;
    LONG i = 0;
    if (element && FAILED(SafeArrayPutElement(*result, &i, element))) {
        SafeArrayDestroy(*result);
        *result = nullptr;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}
uint32_t character(std::wstring_view text, uint32_t at, bool forward) {
    if (forward) {
        if (at == text.size())
            return at;
        ++at;
        if (at < text.size() && IS_HIGH_SURROGATE(text[at - 1]) && IS_LOW_SURROGATE(text[at]))
            ++at;
    } else if (at) {
        --at;
        if (at && IS_LOW_SURROGATE(text[at]) && IS_HIGH_SURROGATE(text[at - 1]))
            --at;
    }
    return at;
}
bool separator(wchar_t c) {
    return iswspace(c) || c == L'\xA0';
}
uint32_t unitStart(std::wstring_view text, uint32_t at, TextUnit unit) {
    if (unit == TextUnit_Character)
        return at;
    if (unit == TextUnit_Word) {
        while (at && (at == text.size() || separator(text[at])))
            --at;
        while (at && !separator(text[at - 1]))
            --at;
        return at;
    }
    if (unit <= TextUnit_Paragraph) {
        auto pos = at ? text.rfind(L'\n', at - 1) : text.npos;
        return pos == text.npos ? 0 : (uint32_t)pos + 1;
    }
    return 0;
}
uint32_t step(std::wstring_view text, uint32_t at, TextUnit unit, bool forward) {
    if (unit == TextUnit_Character)
        return character(text, at, forward);
    if (!forward)
        return at ? unitStart(text, at - 1, unit) : 0;
    if (unit == TextUnit_Word) {
        while (at < text.size() && !separator(text[at]))
            ++at;
        while (at < text.size() && separator(text[at]))
            ++at;
        return at;
    }
    if (unit <= TextUnit_Paragraph) {
        auto pos = text.find(L'\n', at);
        if (pos != text.npos)
            return (uint32_t)pos + 1;
    }
    return (uint32_t)text.size();
}
int advanceBy(std::wstring_view text, uint32_t &pos, TextUnit unit, int count, bool allowEnd) {
    int moved = 0;
    while (moved != count) {
        auto next = step(text, pos, unit, count > 0);
        if (pos == next || (!allowEnd && next == text.size()))
            break;
        pos = next;
        moved += count > 0 ? 1 : -1;
    }
    return moved;
}
LONG blockStyle(const Block &b) {
    if (b.kind == Kind::Heading)
        return StyleId_Heading1 + std::clamp<int>(b.level, 1, 6) - 1;
    if (b.quote)
        return StyleId_Quote;
    if (b.indent)
        return b.ordered ? StyleId_NumberedList : StyleId_BulletedList;
    return StyleId_Normal;
}
} // namespace

class DocumentProvider final : public RuntimeClass<Flags, IRawElementProviderSimple, ITextProvider> {
    HWND window;
    std::weak_ptr<const Document> lastDocument;
    bool lastSource = false;
    uint32_t lastAnchor = 0, lastCaret = 0;

  public:
    ReaderAccessibility *host;
    DocumentProvider(HWND hwnd, ReaderAccessibility *reader) : window(hwnd), host(reader) {}
    void notify() {
        auto current = host->accessibleFrame();
        bool changed = lastDocument.lock() != current.document || lastSource != current.source;
        bool selection = current.anchor != lastAnchor || current.caret != lastCaret;
        lastDocument = current.document;
        lastSource = current.source;
        lastAnchor = current.anchor;
        lastCaret = current.caret;
        if ((changed || selection) && UiaClientsAreListening()) {
            if (changed)
                UiaRaiseAutomationEvent(this, UIA_Text_TextChangedEventId);
            if (selection)
                UiaRaiseAutomationEvent(this, UIA_Text_TextSelectionChangedEventId);
        }
    }
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions *out) override {
        *out = (ProviderOptions)(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID id, IUnknown **out) override {
        *out = nullptr;
        if (!host)
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (id == UIA_TextPatternId)
            return QueryInterface(__uuidof(ITextProvider), (void **)out);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT *out) override {
        VariantInit(out);
        if (!host)
            return UIA_E_ELEMENTNOTAVAILABLE;
        switch (id) {
        case UIA_ControlTypePropertyId:
            return integer(out, UIA_DocumentControlTypeId);
        case UIA_NamePropertyId:
            return stringValue(out,
                               host->accessibleFrame().source ? L"Markdown source" : L"Markdown document");
        case UIA_AutomationIdPropertyId:
            return stringValue(out, L"MarkdownReader");
        case UIA_IsContentElementPropertyId:
        case UIA_IsControlElementPropertyId:
        case UIA_IsTextPatternAvailablePropertyId:
            return boolean(out, true);
        case UIA_HasKeyboardFocusPropertyId:
            return boolean(out, GetFocus() == GetParent(window));
        case UIA_HelpTextPropertyId:
            return stringValue(out, L"Ctrl+Shift+O opens the outline. F7 and Shift+F7 select links. Enter "
                                    L"opens the selected link.");
        default:
            return S_OK;
        }
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple **out) override {
        *out = nullptr;
        return host ? UiaHostProviderFromHwnd(window, out) : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE GetSelection(SAFEARRAY **out) override;
    HRESULT STDMETHODCALLTYPE GetVisibleRanges(SAFEARRAY **out) override;
    HRESULT STDMETHODCALLTYPE RangeFromChild(IRawElementProviderSimple *, ITextRangeProvider **out) override {
        *out = nullptr;
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE RangeFromPoint(UiaPoint point, ITextRangeProvider **out) override;
    HRESULT STDMETHODCALLTYPE get_DocumentRange(ITextRangeProvider **out) override;
    HRESULT STDMETHODCALLTYPE get_SupportedTextSelection(SupportedTextSelection *out) override {
        *out = SupportedTextSelection_Single;
        return S_OK;
    }
};

// A private COM interface permits safe comparisons with ranges from this canvas
// without casting arbitrary ITextRangeProvider pointers into our implementation.
struct __declspec(uuid("43ba39f7-701f-43e1-9ae3-f0b568e4855c")) NativeRange : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE endpoints(DocumentProvider *, uint32_t *, uint32_t *) = 0;
};
class TextRange final : public RuntimeClass<Flags, ITextRangeProvider, NativeRange> {
    ComPtr<DocumentProvider> root;
    std::weak_ptr<const Document> snapshot;
    bool source;
    uint32_t start, end;
    bool current(AccessibleFrame &frame) const {
        if (!root->host)
            return false;
        frame = root->host->accessibleFrame();
        return frame.document && snapshot.lock() == frame.document && source == frame.source;
    }
    HRESULT read(ITextRangeProvider *range, uint32_t &a, uint32_t &b) {
        ComPtr<NativeRange> other;
        if (!range || FAILED(range->QueryInterface(IID_PPV_ARGS(&other))))
            return E_INVALIDARG;
        return other->endpoints(root.Get(), &a, &b);
    }
    void set(TextPatternRangeEndpoint which, uint32_t item) {
        if (which == TextPatternRangeEndpoint_Start) {
            start = item;
            end = std::max(end, item);
        } else {
            end = item;
            start = std::min(start, item);
        }
    }
    uint32_t at(TextPatternRangeEndpoint which) const {
        return which == TextPatternRangeEndpoint_Start ? start : end;
    }

  public:
    TextRange(DocumentProvider *provider, const AccessibleFrame &frame, uint32_t a, uint32_t b)
        : root(provider), snapshot(frame.document), source(frame.source),
          start((uint32_t)std::min<size_t>(a, frame.text.size())),
          end((uint32_t)std::min<size_t>(b, frame.text.size())) {}
    static HRESULT make(DocumentProvider *provider, const AccessibleFrame &frame, uint32_t a, uint32_t b,
                        ITextRangeProvider **out) {
        *out = nullptr;
        if (!frame.document)
            return UIA_E_ELEMENTNOTAVAILABLE;
        auto range = Make<TextRange>(provider, frame, std::min(a, b), std::max(a, b));
        if (!range)
            return E_OUTOFMEMORY;
        *out = range.Detach();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE endpoints(DocumentProvider *provider, uint32_t *a, uint32_t *b) override {
        AccessibleFrame frame;
        if (provider != root.Get() || !current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        *a = start;
        *b = end;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(ITextRangeProvider **out) override {
        AccessibleFrame frame;
        return current(frame) ? make(root.Get(), frame, start, end, out) : UIA_E_ELEMENTNOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE Compare(ITextRangeProvider *other, BOOL *out) override {
        *out = FALSE;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        uint32_t a, b;
        auto hr = read(other, a, b);
        if (SUCCEEDED(hr))
            *out = start == a && end == b;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CompareEndpoints(TextPatternRangeEndpoint here, ITextRangeProvider *other,
                                               TextPatternRangeEndpoint there, int *out) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        uint32_t a, b;
        auto hr = read(other, a, b);
        if (SUCCEEDED(hr))
            *out = (int)at(here) - (int)(there == TextPatternRangeEndpoint_Start ? a : b);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE ExpandToEnclosingUnit(TextUnit unit) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        auto pos = start;
        if (pos == frame.text.size())
            pos = character(frame.text, pos, false);
        start = unitStart(frame.text, pos, unit);
        end = step(frame.text, start, unit, true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID attribute, VARIANT item, BOOL backward,
                                            ITextRangeProvider **out) override {
        *out = nullptr;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (attribute == UIA_IsReadOnlyAttributeId && item.vt == VT_BOOL && item.boolVal)
            return Clone(out);
        if (attribute != UIA_StyleIdAttributeId || item.vt != VT_I4 || frame.blocks->empty() || start == end)
            return S_OK;
        auto &blocks = *frame.blocks;
        auto first = blockAtPosition(blocks, start), last = blockAtPosition(blocks, end - 1);
        for (size_t i = 0; i <= last - first; ++i) {
            auto &b = blocks[backward ? last - i : first + i];
            auto left = std::max(start, b.start), right = std::min(end, b.start + b.length);
            if (left < right && blockStyle(b) == item.lVal)
                return make(root.Get(), frame, left, right, out);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindText(BSTR query, BOOL backward, BOOL ignoreCase,
                                       ITextRangeProvider **out) override {
        *out = nullptr;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (!SysStringLen(query))
            return E_INVALIDARG;
        if (start == end)
            return S_OK;
        int pos = FindStringOrdinal(backward ? FIND_FROMEND : FIND_FROMSTART, frame.text.data() + start,
                                    (int)(end - start), query, (int)SysStringLen(query), ignoreCase);
        return pos < 0 ? S_OK : make(root.Get(), frame, start + pos, start + pos + SysStringLen(query), out);
    }
    HRESULT STDMETHODCALLTYPE GetAttributeValue(TEXTATTRIBUTEID attribute, VARIANT *out) override {
        VariantInit(out);
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (attribute == UIA_IsReadOnlyAttributeId)
            return boolean(out, true);
        if (attribute == UIA_IsHiddenAttributeId)
            return boolean(out, false);
        if (frame.blocks->empty())
            return reserved(out, false);
        auto &blocks = *frame.blocks;
        auto first = blockAtPosition(blocks, start);
        auto &b = blocks[first];
        if (attribute == UIA_StyleIdAttributeId) {
            LONG style = blockStyle(b);
            for (auto i = first + 1; i < blocks.size() && blocks[i].start < end; ++i)
                if (blockStyle(blocks[i]) != style)
                    return reserved(out, true);
            return integer(out, style);
        }
        if (attribute != UIA_StyleNameAttributeId && attribute != UIA_FontWeightAttributeId &&
            attribute != UIA_IsItalicAttributeId && attribute != UIA_UnderlineStyleAttributeId)
            return reserved(out, false);
        if (first + 1 < blocks.size() && end > blocks[first + 1].start)
            return reserved(out, true);
        unsigned style = b.kind == Kind::Heading ? Bold : 0;
        bool link = false;
        for (auto &run : b.runs) {
            if (run.start + run.length <= start)
                continue;
            if (run.start > start && run.start >= end)
                break;
            if (run.start > start || run.start + run.length < end)
                return reserved(out, true);
            style |= run.style;
            link = !run.link.empty();
        }
        if (attribute == UIA_FontWeightAttributeId)
            return integer(out, style & Bold ? FW_BOLD : FW_NORMAL);
        if (attribute == UIA_IsItalicAttributeId)
            return boolean(out, (style & Italic) != 0);
        if (attribute == UIA_UnderlineStyleAttributeId)
            return integer(out, link || (style & Underline) ? TextDecorationLineStyle_Single
                                                            : TextDecorationLineStyle_None);
        return stringValue(out, link                                     ? L"Hyperlink"
                                : b.kind == Kind::Image                  ? L"Image"
                                : b.kind == Kind::Table                  ? L"Table"
                                : b.kind == Kind::Code || (style & Mono) ? L"Code"
                                : b.kind == Kind::Heading                ? L"Heading"
                                : b.quote                                ? L"Quote"
                                : b.indent                               ? L"List"
                                                                         : L"Normal");
    }
    HRESULT STDMETHODCALLTYPE GetBoundingRectangles(SAFEARRAY **out) override try {
        *out = nullptr;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        auto rects = root->host->textBounds(start, end);
        *out = SafeArrayCreateVector(VT_R8, 0, (ULONG)rects.size());
        if (!*out)
            return E_OUTOFMEMORY;
        if (!rects.empty()) {
            void *data;
            if (FAILED(SafeArrayAccessData(*out, &data))) {
                SafeArrayDestroy(*out);
                *out = nullptr;
                return E_FAIL;
            }
            memcpy(data, rects.data(), rects.size() * sizeof(double));
            SafeArrayUnaccessData(*out);
        }
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetEnclosingElement(IRawElementProviderSimple **out) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        return root.CopyTo(out);
    }
    HRESULT STDMETHODCALLTYPE GetText(int limit, BSTR *out) override {
        *out = nullptr;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (limit < -1)
            return E_INVALIDARG;
        uint32_t count = std::min(end - start, (uint32_t)limit);
        if (count && start + count < end && IS_HIGH_SURROGATE(frame.text[start + count - 1]))
            --count;
        *out = SysAllocStringLen(frame.text.data() + start, count);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE Move(TextUnit unit, int count, int *out) override {
        *out = 0;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (!count)
            return S_OK;
        bool empty = start == end;
        if (!empty)
            start = unitStart(frame.text, start, unit);
        *out = advanceBy(frame.text, start, unit, count, empty);
        end = empty ? start : step(frame.text, start, unit, true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint which, TextUnit unit, int count,
                                                 int *out) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        auto pos = at(which);
        *out = advanceBy(frame.text, pos, unit, count, true);
        set(which, pos);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByRange(TextPatternRangeEndpoint which, ITextRangeProvider *other,
                                                  TextPatternRangeEndpoint endpoint) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        uint32_t a, b;
        auto hr = read(other, a, b);
        if (SUCCEEDED(hr))
            set(which, endpoint == TextPatternRangeEndpoint_Start ? a : b);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Select() override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        root->host->selectText(start, end);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE AddToSelection() override {
        return UIA_E_INVALIDOPERATION;
    }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
        return UIA_E_INVALIDOPERATION;
    }
    HRESULT STDMETHODCALLTYPE ScrollIntoView(BOOL top) override try {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        root->host->showText(top || start == end ? start : end - 1, top != FALSE);
        return S_OK;
    } catch (...) {
        return E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE GetChildren(SAFEARRAY **out) override {
        return arrayWith(nullptr, out);
    }
};
HRESULT DocumentProvider::GetSelection(SAFEARRAY **out) {
    *out = nullptr;
    if (!host)
        return UIA_E_ELEMENTNOTAVAILABLE;
    auto frame = host->accessibleFrame();
    ComPtr<ITextRangeProvider> range;
    auto hr = TextRange::make(this, frame, frame.anchor, frame.caret, &range);
    return FAILED(hr) ? hr : arrayWith(range.Get(), out);
}
HRESULT DocumentProvider::GetVisibleRanges(SAFEARRAY **out) try {
    *out = nullptr;
    if (!host)
        return UIA_E_ELEMENTNOTAVAILABLE;
    auto [first, last] = host->visibleText();
    ComPtr<ITextRangeProvider> range;
    auto hr = TextRange::make(this, host->accessibleFrame(), first, last, &range);
    return FAILED(hr) ? hr : arrayWith(range.Get(), out);
} catch (...) {
    return E_FAIL;
}
HRESULT DocumentProvider::RangeFromPoint(UiaPoint point, ITextRangeProvider **out) try {
    *out = nullptr;
    if (!host)
        return UIA_E_ELEMENTNOTAVAILABLE;
    auto pos = host->textAtPoint({(LONG)point.x, (LONG)point.y});
    return TextRange::make(this, host->accessibleFrame(), pos, pos, out);
} catch (...) {
    return E_FAIL;
}
HRESULT DocumentProvider::get_DocumentRange(ITextRangeProvider **out) {
    *out = nullptr;
    if (!host)
        return UIA_E_ELEMENTNOTAVAILABLE;
    auto frame = host->accessibleFrame();
    return TextRange::make(this, frame, 0, (uint32_t)frame.text.size(), out);
}
LRESULT ReaderAccessibility::accessibilityObject(HWND canvas, WPARAM wp, LPARAM lp) {
    if ((LONG)lp != UiaRootObjectId)
        return DefWindowProcW(canvas, WM_GETOBJECT, wp, lp);
    if (!provider)
        provider = Make<DocumentProvider>(canvas, this).Detach();
    return provider ? UiaReturnRawElementProvider(canvas, wp, lp, provider) : 0;
}
void ReaderAccessibility::disconnectAccessibility(HWND canvas) {
    if (auto old = std::exchange(provider, nullptr)) {
        old->host = nullptr;
        UiaReturnRawElementProvider(canvas, 0, 0, nullptr);
        old->Release();
    }
}
void ReaderAccessibility::notifyAccessibility() {
    if (provider) {
        ComPtr<DocumentProvider> active(provider);
        active->notify();
    }
}
} // namespace vm
