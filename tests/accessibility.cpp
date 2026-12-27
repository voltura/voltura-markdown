#include <iostream>
#include <ole2.h>
#include <stdexcept>
#include <string>
#include <uiautomation.h>
#include <windows.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
namespace {
void require(bool ok, const char *what) {
    if (!ok)
        throw std::runtime_error(what);
}
using Range = ComPtr<IUIAutomationTextRange>;
using Pattern = ComPtr<IUIAutomationTextPattern>;
std::wstring text(const Range &range, int limit = -1) {
    BSTR data = nullptr;
    require(range && SUCCEEDED(range->GetText(limit, &data)) && data, "read actual document range");
    std::wstring result(data, SysStringLen(data));
    SysFreeString(data);
    return result;
}
Range match(const Range &document, const wchar_t *term) {
    BSTR query = SysAllocString(term);
    Range result;
    auto hr = document->FindText(query, FALSE, TRUE, &result);
    SysFreeString(query);
    require(SUCCEEDED(hr) && result, "find text");
    return result;
}
Range firstRange(Pattern &pattern, bool visible = false) {
    ComPtr<IUIAutomationTextRangeArray> ranges;
    require(SUCCEEDED(visible ? pattern->GetVisibleRanges(&ranges) : pattern->GetSelection(&ranges)) &&
                ranges,
            "retrieve ranges");
    Range result;
    require(SUCCEEDED(ranges->GetElement(0, &result)) && result, "get first range");
    return result;
}
int failures = 0;
void check(bool ok, const char *description) {
    if (!ok) {
        std::cerr << "Regression " << description << '\n';
        ++failures;
    }
}
void checkFormatting(const Range &doc) {
    auto bold = match(doc, L"old");
    check(SUCCEEDED(bold->ExpandToEnclosingUnit(TextUnit_Format)) && text(bold) == L"bold",
          "059 expanding a format range stops at emphasis boundaries");
    int moved = 0;
    check(SUCCEEDED(bold->Move(TextUnit_Format, 1, &moved)) && moved == 1 &&
              text(bold).starts_with(L" text."),
          "059 moving by format reaches the next span on the same line");
    auto mixed = match(doc, L"some bold text");
    VARIANT value{};
    check(SUCCEEDED(mixed->GetAttributeValue(UIA_IsItalicAttributeId, &value)) && value.vt == VT_BOOL &&
              value.boolVal == VARIANT_FALSE,
          "060 bold emphasis does not make an otherwise uniform italic attribute mixed");
    VariantClear(&value);
    check(SUCCEEDED(mixed->GetAttributeValue(UIA_FontWeightAttributeId, &value)) && value.vt == VT_UNKNOWN,
          "060 a genuinely mixed property remains mixed");
    VariantClear(&value);
    auto paragraphs = match(doc, L"Paragraph 1 with sample text.");
    auto next = match(doc, L"Paragraph 2 with sample text.");
    require(SUCCEEDED(paragraphs->MoveEndpointByRange(TextPatternRangeEndpoint_End, next.Get(),
                                                      TextPatternRangeEndpoint_End)),
            "span two paragraphs");
    check(SUCCEEDED(paragraphs->GetAttributeValue(UIA_FontWeightAttributeId, &value)) && value.vt == VT_I4 &&
              value.lVal == FW_NORMAL,
          "061 plain text across paragraph boundaries reports a uniform weight");
    VariantClear(&value);
    Range found;
    value.vt = VT_I4;
    value.lVal = FW_BOLD;
    check(SUCCEEDED(mixed->FindAttribute(UIA_FontWeightAttributeId, value, TRUE, &found)) && found &&
              text(found) == L"bold",
          "062 attribute search can locate the formatting exposed by the reader");
    VariantClear(&value);
    auto nested = match(doc, L"Nested title");
    check(SUCCEEDED(nested->GetAttributeValue(UIA_StyleIdAttributeId, &value)) && value.vt == VT_I4 &&
              value.lVal == StyleId_Heading3,
          "063 assistive technology detects a heading inside a table cell");
    VariantClear(&value);
}
void checkLinks(HWND window, Pattern &pattern) {
    auto next = [&] {
        SendMessageW(window, WM_KEYDOWN, VK_F7, 0);
        return text(firstRange(pattern));
    };
    SendMessageW(window, WM_KEYDOWN, VK_HOME, 0);
    require(next() == L"jump", "first link");
    auto label = next();
    check(label == L"one two three", "065 F7 selects a whole formatted link in one step");
    for (int i = 0; i < 6 && !label.starts_with(L"left"); ++i)
        label = next();
    check(label == L"left" && next() == L"right", "066 adjacent links to the same target remain distinct");
    for (int i = 0; i < 6 && !label.starts_with(L"near"); ++i)
        label = next();
    require(label == L"near" && next().empty(), "focus an image link without alt text");
    SendMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
    check(text(firstRange(pattern, true)).find(L"Final section") != std::wstring::npos,
          "067 Enter activates a focused image link with no alt text");
    SendMessageW(window, WM_KEYDOWN, VK_HOME, 0);
    for (int i = 0; i < 10 && !next().empty(); ++i) {
    }
    check(next() == L"after", "067 F7 can leave an image link with no alt text");
    SendMessageW(window, WM_KEYDOWN, VK_END, 0);
    require(next() == L"Back to top", "last link");
    SendMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
    check(text(firstRange(pattern, true)).starts_with(L"Heading"),
          "087 an empty fragment navigates back to the start of the document");
}
void verify(HWND window) {
    HWND canvas = FindWindowExW(window, nullptr, L"VolturaMarkdownCanvas", nullptr);
    require(canvas != nullptr, "native canvas");
    ComPtr<IUIAutomation> client;
    require(SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&client))),
            "create UI Automation client");
    ComPtr<IUIAutomationElement> element;
    require(SUCCEEDED(client->ElementFromHandle(canvas, &element)) && element, "get native canvas");
    CONTROLTYPEID type = 0;
    require(SUCCEEDED(element->get_CurrentControlType(&type)) && type == UIA_DocumentControlTypeId,
            "expose canvas as a document");
    Pattern pattern;
    require(SUCCEEDED(element->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(&pattern))) && pattern,
            "provide TextPattern to external clients");
    Range doc;
    require(SUCCEEDED(pattern->get_DocumentRange(&doc)) && text(doc, 7) == L"Heading",
            "expose formatted heading without Markdown markers");
    require(text(firstRange(pattern, true)).find(L"Final section") == std::wstring::npos,
            "visible ranges exclude distant text");
    auto heading = match(doc, L"HEADING");
    VARIANT value{};
    require(SUCCEEDED(heading->GetAttributeValue(UIA_StyleIdAttributeId, &value)) && value.vt == VT_I4 &&
                value.lVal == StyleId_Heading1,
            "expose heading semantics");
    VariantClear(&value);
    Range cloned;
    BOOL equal = FALSE;
    require(SUCCEEDED(heading->Clone(&cloned)) && SUCCEEDED(heading->Compare(cloned.Get(), &equal)) && equal,
            "clone and compare ranges");
    int moved = 0;
    require(
        SUCCEEDED(cloned->MoveEndpointByUnit(TextPatternRangeEndpoint_End, TextUnit_Character, -2, &moved)) &&
            moved == -2 && text(cloned) == L"Headi",
        "move range endpoints");
    auto last = match(doc, L"final section");
    require(SUCCEEDED(last->Select()) && text(firstRange(pattern)) == L"Final section", "select text");
    require(SUCCEEDED(last->ScrollIntoView(TRUE)), "scroll range into view");
    require(text(firstRange(pattern, true)).find(L"Final section") != std::wstring::npos,
            "scroll destination");
    SAFEARRAY *rects = nullptr;
    require(SUCCEEDED(last->GetBoundingRectangles(&rects)) && rects && rects->rgsabound[0].cElements >= 4,
            "screen rectangles for visible text");
    SafeArrayDestroy(rects);
    SendMessageW(window, WM_KEYDOWN, VK_HOME, 0);
    SendMessageW(window, WM_KEYDOWN, VK_F7, 0);
    require(text(firstRange(pattern)) == L"jump", "F7 link navigation");
    SendMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
    require(text(firstRange(pattern, true)).find(L"Final section") != std::wstring::npos,
            "Enter follows link");
    checkFormatting(doc);
    checkLinks(window, pattern);
    SendMessageW(window, WM_COMMAND, 102, 0);
    BSTR old = nullptr;
    require(FAILED(doc->GetText(8, &old)), "invalidate stale range on source switch");
    Range raw;
    require(SUCCEEDED(pattern->get_DocumentRange(&raw)) && text(raw, 9) == L"# Heading", "raw source text");
    auto solo = match(raw, L"Solo two");
    check(SUCCEEDED(solo->ExpandToEnclosingUnit(TextUnit_Line)) && text(solo) == L"Solo two\r",
          "064 source range navigation respects standalone carriage returns");
    SendMessageW(window, WM_COMMAND, 102, 0);
    SendMessageW(window, WM_COMMAND, 161, 0);
    auto panel = FindWindowExW(window, nullptr, L"VolturaMarkdownEditor", nullptr);
    require(panel != nullptr, "editor for preview task test");
    auto input = GetDlgItem(panel, 100);
    if (!IsWindowVisible(canvas))
        SendMessageW(panel, WM_COMMAND, 12, 0);
    auto deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
        wchar_t status[80]{};
        SendMessageW(GetDlgItem(panel, 9), WM_GETTEXT, 80, (LPARAM)status);
        if (IsWindowVisible(canvas) && wcsstr(status, L"warning")) {
            Sleep(150);
            break;
        }
        Sleep(25);
    }
    require(IsWindowVisible(canvas), "split preview is visible");
    Range preview;
    require(SUCCEEDED(pattern->get_DocumentRange(&preview)), "get editable preview");
    auto codeLine = match(preview, L"third();");
    require(SUCCEEDED(codeLine->ScrollIntoView(TRUE)), "scroll to editable code");
    rects = nullptr;
    require(SUCCEEDED(codeLine->GetBoundingRectangles(&rects)) && rects && rects->rgsabound[0].cElements >= 4,
            "code line position");
    auto bounds = (double *)rects->pvData;
    POINT codePoint{(LONG)(bounds[0] + bounds[2] / 2), (LONG)(bounds[1] + bounds[3] / 2)};
    SafeArrayDestroy(rects);
    ScreenToClient(canvas, &codePoint);
    auto codeCoords = MAKELPARAM(codePoint.x, codePoint.y);
    SendMessageW(canvas, WM_LBUTTONDOWN, MK_LBUTTON | MK_CONTROL, codeCoords);
    SendMessageW(canvas, WM_LBUTTONUP, MK_CONTROL, codeCoords);
    auto line = SendMessageW(input, EM_LINEFROMCHAR, (WPARAM)-1, 0);
    require(line == 9, "Ctrl+click moves the editor to the third line of a code block");
    auto box = match(preview, L"☐");
    require(SUCCEEDED(box->ScrollIntoView(TRUE)), "scroll to editable task");
    rects = nullptr;
    require(SUCCEEDED(box->GetBoundingRectangles(&rects)) && rects && rects->rgsabound[0].cElements >= 4,
            "task position");
    auto r = (double *)rects->pvData;
    POINT point{(LONG)(r[0] + r[2] / 2), (LONG)(r[1] + r[3] / 2)};
    SafeArrayDestroy(rects);
    ScreenToClient(canvas, &point);
    auto coords = MAKELPARAM(point.x, point.y);
    SendMessageW(canvas, WM_LBUTTONDOWN, MK_LBUTTON, coords);
    SendMessageW(canvas, WM_LBUTTONUP, 0, coords);
    auto sourceText = [&] {
        wchar_t value[256]{};
        SendMessageW(input, WM_GETTEXT, 256, (LPARAM)value);
        return std::wstring(value);
    };
    require(sourceText().find(L"[x] Task") != std::wstring::npos,
            "clicking preview task edits underlying Markdown");
    SendMessageW(input, WM_UNDO, 0, 0);
    require(sourceText().find(L"[ ] Task") != std::wstring::npos, "task toggle is one undo step");
    require(!failures, "reader regression checks");
    std::cout << "PASS: preview task click and undo\n";
    std::cout << "PASS: UI Automation text, selection, heading style, ranges, viewport, keyboard links and "
                 "source\n";
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int status = 0;
    try {
        require(argc == 2, "expected test viewer HWND");
        verify((HWND)(UINT_PTR)std::stoull(argv[1]));
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        status = 1;
    }
    CoUninitialize();
    return status;
}
