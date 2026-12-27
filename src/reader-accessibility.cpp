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
LONG blockStyle(const Block &b) {
    if (b.kind == Kind::Heading)
        return StyleId_Heading1 + std::clamp<int>(b.level, 1, 6) - 1;
    if (b.quote)
        return StyleId_Quote;
    if (b.indent)
        return b.ordered ? StyleId_NumberedList : StyleId_BulletedList;
    return StyleId_Normal;
}
struct Property {
    VARTYPE type = VT_EMPTY;
    LONG number = 0;
    std::wstring_view name;
    bool operator==(const Property &) const = default;
    bool matches(const VARIANT &item) const {
        if (type != item.vt)
            return false;
        switch (type) {
        case VT_BOOL:
            return (item.boolVal != VARIANT_FALSE) == (number != 0);
        case VT_I4:
            return item.lVal == number;
        case VT_BSTR:
            return item.bstrVal && name == std::wstring_view(item.bstrVal, SysStringLen(item.bstrVal));
        default:
            return false;
        }
    }
    HRESULT copyTo(VARIANT *out) const {
        if (type == VT_BOOL)
            return boolean(out, number != 0);
        if (type == VT_I4)
            return integer(out, number);
        if (type == VT_BSTR)
            return stringValue(out, name);
        return reserved(out, false);
    }
};
struct Format {
    uint32_t first, last;
    const Block *block;
    unsigned flags;
    bool link = false;
    bool table = false;
    Property get(TEXTATTRIBUTEID attribute) const {
        auto &b = *block;
        if (attribute == UIA_StyleIdAttributeId)
            return {VT_I4, blockStyle(b)};
        if (attribute == UIA_FontWeightAttributeId)
            return {VT_I4, flags & Bold ? FW_BOLD : FW_NORMAL};
        if (attribute == UIA_IsItalicAttributeId)
            return {VT_BOOL, (flags & Italic) != 0};
        if (attribute == UIA_UnderlineStyleAttributeId)
            return {VT_I4, link || (flags & Underline) ? TextDecorationLineStyle_Single
                                                       : TextDecorationLineStyle_None};
        if (attribute == UIA_StyleNameAttributeId)
            return {VT_BSTR, 0,
                    link                                     ? L"Hyperlink"
                    : b.kind == Kind::Image                  ? L"Image"
                    : b.kind == Kind::Code || (flags & Mono) ? L"Code"
                    : b.kind == Kind::Heading                ? L"Heading"
                    : b.quote                                ? L"Quote"
                    : b.indent                               ? L"List"
                    : table                                  ? L"Table"
                                                             : L"Normal"};
        return {};
    }
};
// Locate a single interval in logical text order. Long table rows may be
// interleaved in layout order, and cells can contain independent block styles.
Format formatAt(const AccessibleFrame &frame, uint32_t at) {
    auto limit = (uint32_t)frame.text.size();
    if (at && at == limit)
        --at;
    const Blocks *blocks = frame.blocks;
    Format result{0, limit, nullptr, 0};
    for (;;) {
        auto index = blockAtPosition(*blocks, at);
        const auto &b = (*blocks)[index];
        result.block = &b;
        result.first = std::max(result.first, b.start);
        if (b.kind != Kind::Table) {
            if (index + 1 < blocks->size())
                result.last = std::min(result.last, (*blocks)[index + 1].start);
            break;
        }
        result.table = true;
        const Blocks *children = nullptr;
        bool inCell = false;
        result.last = std::min(result.last, b.start + b.length + 1);
        for (auto &cell : b.cells) {
            if (cell.start > at)
                result.last = std::min(result.last, cell.start);
            else if (cell.start + cell.length <= at)
                result.first = std::max(result.first, cell.start + cell.length);
            else {
                result.first = std::max(result.first, cell.start);
                result.last = std::min(result.last, cell.start + cell.length);
                if (cell.header)
                    result.flags |= Bold;
                inCell = true;
                children = cell.content.get();
                break;
            }
        }
        if (b.table && b.table->captions && !b.table->captions->empty()) {
            auto &captions = *b.table->captions;
            if (at >= captions.front().start && at < captions.back().start + captions.back().length)
                children = &captions;
        }
        if (!inCell && !children) {
            // A separator between interleaved cells has no style interval
            // of its own. Visit the adjacent character in logical order.
            result.first = at;
            result.last = at + 1;
        }
        if (!children || children->empty())
            break;
        blocks = children;
    }
    auto &b = *result.block;
    if (b.kind == Kind::Heading || b.header)
        result.flags |= Bold;
    auto run = std::upper_bound(b.runs.begin(), b.runs.end(), at,
                                [](uint32_t pos, const Run &r) { return pos < r.start; });
    if (run != b.runs.end())
        result.last = std::min(result.last, run->start);
    if (run != b.runs.begin()) {
        --run;
        auto end = run->start + run->length;
        if (at < end) {
            result.first = std::max(result.first, run->start);
            result.last = std::min(result.last, end);
            result.flags |= run->style;
            result.link = !run->link.empty();
        } else
            result.first = std::max(result.first, end);
    }
    result.first = std::min(result.first, at);
    result.last = std::min(limit, std::max(result.last, at + 1));
    return result;
}
uint32_t unitStart(const AccessibleFrame &frame, uint32_t at, TextUnit unit) {
    auto text = frame.text;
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
        if (unit == TextUnit_Format && !frame.blocks->empty())
            return formatAt(frame, at).first;
        if (at && at < text.size() && text[at] == L'\n' && text[at - 1] == L'\r')
            --at;
        auto pos = at ? text.find_last_of(L"\r\n", at - 1) : text.npos;
        return pos == text.npos ? 0 : (uint32_t)pos + 1;
    }
    return 0;
}
uint32_t step(const AccessibleFrame &frame, uint32_t at, TextUnit unit, bool forward) {
    auto text = frame.text;
    if (unit == TextUnit_Character)
        return character(text, at, forward);
    if (!forward)
        return at ? unitStart(frame, at - 1, unit) : 0;
    if (unit == TextUnit_Word) {
        while (at < text.size() && !separator(text[at]))
            ++at;
        while (at < text.size() && separator(text[at]))
            ++at;
        return at;
    }
    if (unit <= TextUnit_Paragraph) {
        if (unit == TextUnit_Format && !frame.blocks->empty())
            return formatAt(frame, at).last;
        auto pos = text.find_first_of(L"\r\n", at);
        if (pos != text.npos)
            return (uint32_t)pos + 1 +
                   (text[pos] == L'\r' && pos + 1 < text.size() && text[pos + 1] == L'\n');
    }
    return (uint32_t)text.size();
}
int advanceBy(const AccessibleFrame &frame, uint32_t &pos, TextUnit unit, int count, bool allowEnd) {
    int moved = 0;
    while (moved != count) {
        auto next = step(frame, pos, unit, count > 0);
        if (pos == next || (!allowEnd && next == frame.text.size()))
            break;
        pos = next;
        moved += count > 0 ? 1 : -1;
    }
    return moved;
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
        start = unitStart(frame, pos, unit);
        end = step(frame, start, unit, true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindAttribute(TEXTATTRIBUTEID attribute, VARIANT item, BOOL backward,
                                            ITextRangeProvider **out) override {
        *out = nullptr;
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        if (attribute == UIA_IsReadOnlyAttributeId || attribute == UIA_IsHiddenAttributeId)
            return item.vt == VT_BOOL &&
                           (item.boolVal != VARIANT_FALSE) == (attribute == UIA_IsReadOnlyAttributeId)
                       ? Clone(out)
                       : S_OK;
        if (frame.blocks->empty() || start == end)
            return S_OK;
        uint32_t first = end, last = start;
        for (auto pos = backward ? end : start; backward ? pos > start : pos < end;) {
            auto format = formatAt(frame, backward ? pos - 1 : pos);
            auto property = format.get(attribute);
            if (property.type == VT_EMPTY)
                return S_OK;
            if (property.matches(item)) {
                first = std::min(first, format.first);
                last = std::max(last, format.last);
            } else if (first < last)
                break;
            pos = backward ? format.first : format.last;
        }
        return first < last ? make(root.Get(), frame, std::max(first, start), std::min(last, end), out)
                            : S_OK;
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
        auto format = formatAt(frame, start);
        auto property = format.get(attribute);
        if (property.type == VT_EMPTY)
            return reserved(out, false);
        while (format.last < end) {
            format = formatAt(frame, format.last);
            if (format.get(attribute) != property)
                return reserved(out, true);
        }
        return property.copyTo(out);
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
            start = unitStart(frame, start, unit);
        *out = advanceBy(frame, start, unit, count, empty);
        end = empty ? start : step(frame, start, unit, true);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE MoveEndpointByUnit(TextPatternRangeEndpoint which, TextUnit unit, int count,
                                                 int *out) override {
        AccessibleFrame frame;
        if (!current(frame))
            return UIA_E_ELEMENTNOTAVAILABLE;
        auto pos = at(which);
        *out = advanceBy(frame, pos, unit, count, true);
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
