#include "editor-tools.h"
#include "image-layout.h"
#include "images.h"
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <functional>
#include <map>
#include <ranges>
#include <richedit.h>
#include <richole.h>
#include <shlwapi.h>
#include <sstream>
#include <stdexcept>

namespace vm {
void printDocument(const Document &document, HDC printer, const std::filesystem::path &pdf,
                   const std::atomic_bool *cancel) {
    auto active = [&] {
        if (cancel && cancel->load())
            throw std::runtime_error("Printing cancelled.");
    };
    struct Com {
        HRESULT status = OleInitialize(nullptr);
        ~Com() {
            if (SUCCEEDED(status))
                OleUninitialize();
        }
    } com;
    HMODULE library = LoadLibraryW(L"Msftedit.dll");
    if (!library)
        throw std::runtime_error("Windows text printing is unavailable.");
    HWND text = CreateWindowExW(0, MSFTEDIT_CLASS, L"", ES_MULTILINE, 0, 0, 1, 1, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    bool started = false;
    try {
        if (!text)
            throw std::runtime_error("Could not prepare the print document.");
        class Storage final : public IRichEditOleCallback {
            ULONG refs = 1;

          public:
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override {
                if (!out)
                    return E_POINTER;
                *out = nullptr;
                if (id == __uuidof(IUnknown) || id == IID_IRichEditOleCallback) {
                    *out = this;
                    AddRef();
                    return S_OK;
                }
                return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override {
                return ++refs;
            }
            ULONG STDMETHODCALLTYPE Release() override {
                auto n = --refs;
                if (!n)
                    delete this;
                return n;
            }
            HRESULT STDMETHODCALLTYPE GetNewStorage(IStorage **out) override {
                ILockBytes *bytes = nullptr;
                auto result = CreateILockBytesOnHGlobal(nullptr, TRUE, &bytes);
                if (FAILED(result))
                    return result;
                result = StgCreateDocfileOnILockBytes(
                    bytes, STGM_SHARE_EXCLUSIVE | STGM_READWRITE | STGM_CREATE, 0, out);
                bytes->Release();
                return result;
            }
            HRESULT STDMETHODCALLTYPE GetInPlaceContext(IOleInPlaceFrame **, IOleInPlaceUIWindow **,
                                                        LPOLEINPLACEFRAMEINFO) override {
                return E_NOTIMPL;
            }
            HRESULT STDMETHODCALLTYPE ShowContainerUI(BOOL) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE QueryInsertObject(LPCLSID, IStorage *, LONG) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE DeleteObject(IOleObject *) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE QueryAcceptData(IDataObject *, CLIPFORMAT *, DWORD, BOOL,
                                                      HGLOBAL) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE GetClipboardData(CHARRANGE *, DWORD, IDataObject **) override {
                return E_NOTIMPL;
            }
            HRESULT STDMETHODCALLTYPE GetDragDropEffect(BOOL, DWORD, LPDWORD) override {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE GetContextMenu(WORD, IOleObject *, CHARRANGE *, HMENU *) override {
                return E_NOTIMPL;
            }
        };
        auto storage = new Storage;
        SendMessageW(text, EM_SETOLECALLBACK, 0, (LPARAM)storage);
        storage->Release();
        SendMessageW(text, EM_SETTEXTMODE, TM_RICHTEXT, 0);
        SendMessageW(text, EM_EXLIMITTEXT, 0, 500000000);
        SETTEXTEX set{ST_DEFAULT, 1200};
        SendMessageW(text, EM_SETTEXTEX, (WPARAM)&set, (LPARAM)document.text.c_str());
        CHARFORMAT2W normal{sizeof(normal)};
        normal.dwMask = CFM_FACE | CFM_SIZE;
        normal.yHeight = 220;
        wcscpy_s(normal.szFaceName, L"Segoe UI");
        SendMessageW(text, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&normal);
        for (auto &block : document.blocks) {
            active();
            CHARRANGE range{(LONG)block.start, (LONG)(block.start + block.length)};
            SendMessageW(text, EM_EXSETSEL, 0, (LPARAM)&range);
            CHARFORMAT2W format = normal;
            format.dwMask |= CFM_BOLD;
            format.dwEffects = block.kind == Kind::Heading ? CFE_BOLD : 0;
            if (block.kind == Kind::Heading)
                format.yHeight = block.level == 1 ? 440 : block.level == 2 ? 340 : 280;
            if (block.kind == Kind::Code)
                wcscpy_s(format.szFaceName, L"Consolas");
            SendMessageW(text, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&format);
            for (auto &run : block.runs) {
                range = {(LONG)run.start, (LONG)(run.start + run.length)};
                SendMessageW(text, EM_EXSETSEL, 0, (LPARAM)&range);
                auto inlineFormat = format;
                inlineFormat.dwMask = CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_SUBSCRIPT |
                                      CFM_SUPERSCRIPT | CFM_FACE | CFM_SIZE;
                inlineFormat.dwEffects = ((run.style & Bold) ? CFE_BOLD : 0) |
                                         ((run.style & Italic) ? CFE_ITALIC : 0) |
                                         ((run.style & Underline) ? CFE_UNDERLINE : 0) |
                                         ((run.style & Strike) ? CFE_STRIKEOUT : 0) |
                                         ((run.style & Superscript) ? CFE_SUPERSCRIPT
                                          : (run.style & Subscript) ? CFE_SUBSCRIPT
                                                                    : 0);
                if (run.style & Mono)
                    wcscpy_s(inlineFormat.szFaceName, L"Consolas");
                if (run.style & Small)
                    inlineFormat.yHeight = MulDiv(inlineFormat.yHeight, 83, 100);
                if (block.kind == Kind::Heading)
                    inlineFormat.dwEffects |= CFE_BOLD;
                SendMessageW(text, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&inlineFormat);
            }
        }
        auto rtfText = [](std::wstring_view value) {
            std::string out;
            for (auto c : value) {
                if (c == '\\' || c == '{' || c == '}') {
                    out += '\\';
                    out += (char)c;
                } else if (c == '\n' || c == '\r')
                    out += "\\line ";
                else if (c < 128)
                    out += (char)c;
                else
                    out += "\\u" + std::to_string((short)c) + "?";
            }
            return out;
        };
        auto styledRtf = [&](uint32_t start, uint32_t length, const std::vector<Run> &runs) {
            std::string out;
            size_t at = start, end = (size_t)start + length;
            auto plain = [&](size_t first, size_t last) {
                return rtfText(std::wstring_view(document.text).substr(first, last - first));
            };
            for (const auto &run : runs) {
                size_t first = std::max<size_t>(at, run.start),
                       last = std::min<size_t>(end, (size_t)run.start + run.length);
                if (first >= last)
                    continue;
                out += plain(at, first) + "{";
                if (run.style & Bold)
                    out += "\\b ";
                if (run.style & Italic)
                    out += "\\i ";
                if (run.style & Underline)
                    out += "\\ul ";
                if (run.style & Strike)
                    out += "\\strike ";
                if (run.style & Mono)
                    out += "\\f1 ";
                if (run.style & Superscript)
                    out += "\\super ";
                else if (run.style & Subscript)
                    out += "\\sub ";
                if (run.style & Small)
                    out += "\\fs18 ";
                out += plain(first, last) + "}";
                at = last;
            }
            out += plain(at, end);
            return out;
        };
        auto streamRtf = [&](LONG start, LONG end, const std::string &rtf) {
            CHARRANGE range{start, end};
            SendMessageW(text, EM_EXSETSEL, 0, (LPARAM)&range);
            struct Buffer {
                const std::string &text;
                size_t offset = 0;
            } buffer{rtf};
            EDITSTREAM stream{};
            stream.dwCookie = (DWORD_PTR)&buffer;
            stream.pfnCallback = [](DWORD_PTR cookie, LPBYTE bytes, LONG count, LONG *written) -> DWORD {
                auto &b = *(Buffer *)cookie;
                *written = (LONG)std::min<size_t>(count, b.text.size() - b.offset);
                memcpy(bytes, b.text.data() + b.offset, *written);
                b.offset += *written;
                return 0;
            };
            SendMessageW(text, EM_STREAMIN, SF_RTF | SFF_SELECTION, (LPARAM)&stream);
            if (stream.dwError)
                throw std::runtime_error("Could not prepare formatted print content.");
        };
        auto imageRtf = [&](const Block &imageBlock, int maximumWidth) {
            std::string imagesRtf;
            try {
                std::atomic_bool running = false;
                auto image = imageForExport(imageBlock.image->source(false), document.path.wstring(),
                                            cancel ? *cancel : running);
                active();
                size_t stride = ((size_t)image.width * 3 + 3) & ~size_t(3);
                std::vector<unsigned char> dib(sizeof(BITMAPINFOHEADER) + stride * image.height, 0);
                BITMAPINFOHEADER info{sizeof(info),
                                      (LONG)image.width,
                                      (LONG)image.height,
                                      1,
                                      24,
                                      BI_RGB,
                                      (DWORD)(stride * image.height),
                                      0,
                                      0,
                                      0,
                                      0};
                memcpy(dib.data(), &info, sizeof(info));
                for (size_t y = 0; y < image.height; ++y)
                    for (size_t x = 0; x < image.width; ++x) {
                        auto src = image.pixels.data() + (y * image.width + x) * 4;
                        auto dst = dib.data() + sizeof(info) + (image.height - 1 - y) * stride + x * 3;
                        for (unsigned c = 0; c < 3; ++c)
                            dst[c] = (BYTE)std::min(255u, (unsigned)src[c] + 255 - src[3]);
                    }
                int width =
                        MulDiv(GetDeviceCaps(printer, HORZRES), 1440, GetDeviceCaps(printer, LOGPIXELSX)) -
                        1440,
                    height =
                        MulDiv(GetDeviceCaps(printer, VERTRES), 1440, GetDeviceCaps(printer, LOGPIXELSY)) -
                        1840;
                auto [displayWidth, displayHeight] =
                    imageDisplaySize(imageBlock, image.width, image.height,
                                     std::max(1, std::min(width, maximumWidth)) / 15.f, 1);
                double scale = std::min(15., std::max(1, height) / (double)displayHeight);
                std::string rtf = "{\\pict\\dibitmap0\\wbmbitspixel24\\wbmplanes1\\wbmwidthbytes" +
                                  std::to_string(stride) + "\\picw" + std::to_string(image.width) + "\\pich" +
                                  std::to_string(image.height) + "\\picwgoal" +
                                  std::to_string((int)(displayWidth * scale)) + "\\pichgoal" +
                                  std::to_string((int)(displayHeight * scale)) + " ";
                constexpr char hex[] = "0123456789abcdef";
                rtf.reserve(rtf.size() + dib.size() * 2 + 2);
                for (auto b : dib) {
                    rtf += hex[b >> 4];
                    rtf += hex[b & 15];
                }
                rtf += "}";
                imagesRtf += rtf;
            } catch (const std::exception &) {
                active();
                // Preserve the existing alt text when an image is unavailable, as in reading mode.
                imagesRtf +=
                    rtfText(std::wstring_view(document.text).substr(imageBlock.start, imageBlock.length));
            }
            return imagesRtf;
        };
        auto cellRtf = [&](uint32_t start, uint32_t length, const std::shared_ptr<Blocks> &content,
                           const std::vector<Run> &runs, int maximumWidth) {
            std::vector<const Block *> pictures;
            std::function<void(const Blocks &)> collect = [&](const Blocks &blocks) {
                for (auto &b : blocks) {
                    active();
                    if (b.image && b.image->inlineImages)
                        collect(*b.image->inlineImages);
                    else if (b.image && b.image->icons)
                        collect(*b.image->icons);
                    else if (b.image)
                        pictures.push_back(&b);
                    if (b.table && b.table->captions)
                        collect(*b.table->captions);
                    for (auto &cell : b.cells)
                        if (cell.content)
                            collect(*cell.content);
                }
            };
            if (content)
                collect(*content);
            std::stable_sort(pictures.begin(), pictures.end(),
                             [](const Block *a, const Block *b) { return a->start < b->start; });
            std::string rtf;
            uint32_t at = start, end = start + length;
            for (auto picture : pictures) {
                rtf += styledRtf(at, picture->start - at, runs);
                rtf += imageRtf(*picture, maximumWidth);
                at = picture->start + picture->length;
            }
            rtf += styledRtf(at, end - at, runs);
            return rtf;
        };
        // Replace from the end so original rendered offsets remain valid for earlier blocks.
        for (size_t i = document.blocks.size(); i-- > 0;) {
            active();
            auto &block = document.blocks[i];
            if (block.table) {
                std::string rtf = "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Segoe UI;}{\\f1 Consolas;}}\\fs22 ";
                int pageWidth =
                    MulDiv(GetDeviceCaps(printer, HORZRES), 1440, GetDeviceCaps(printer, LOGPIXELSX)) - 1440;
                std::vector<const Cell *> ordered, activeCells;
                for (auto &cell : block.cells)
                    ordered.push_back(&cell);
                std::stable_sort(ordered.begin(), ordered.end(),
                                 [](const Cell *a, const Cell *b) { return a->row < b->row; });
                if (block.table->captions)
                    for (auto &caption : *block.table->captions)
                        rtf +=
                            rtfText(std::wstring_view(document.text).substr(caption.start, caption.length)) +
                            "\\par ";
                size_t next = 0;
                for (unsigned row = 0; row < block.table->rows; ++row) {
                    active();
                    std::erase_if(activeCells,
                                  [&](const Cell *cell) { return cell->row + cell->rows <= row; });
                    while (next < ordered.size() && ordered[next]->row == row)
                        activeCells.push_back(ordered[next++]);
                    std::stable_sort(activeCells.begin(), activeCells.end(),
                                     [](const Cell *a, const Cell *b) { return a->column < b->column; });
                    rtf += "\\trowd\\trgaph80 ";
                    std::vector<const Cell *> slots;
                    unsigned column = 0;
                    for (auto cell : activeCells) {
                        if (cell->column < column)
                            continue; // Recover overlapping, invalid table models safely.
                        if (cell->column > column) {
                            rtf += "\\cellx" +
                                   std::to_string((uint64_t)cell->column * pageWidth / block.table->columns);
                            slots.push_back(nullptr);
                        }
                        if (cell->rows > 1)
                            rtf += cell->row == row ? "\\clvmgf " : "\\clvmrg ";
                        rtf += "\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10\\clbrdrb\\brdrs\\brdrw10\\"
                               "clbrdrr\\brdrs\\brdrw10\\cellx" +
                               std::to_string((uint64_t)(cell->column + cell->colSpan) * pageWidth /
                                              block.table->columns);
                        slots.push_back(cell);
                        column = cell->column + cell->colSpan;
                    }
                    if (column < block.table->columns) {
                        rtf += "\\cellx" + std::to_string(pageWidth);
                        slots.push_back(nullptr);
                    }
                    for (auto cell : slots) {
                        rtf += "\\pard\\intbl ";
                        if (cell && cell->row == row) {
                            rtf += cell->align == 3 ? "\\qr " : cell->align == 2 ? "\\qc " : "\\ql ";
                            if (cell->header)
                                rtf += "\\b ";
                            rtf += cellRtf(
                                cell->start, cell->length, cell->content, block.runs,
                                std::max(1, MulDiv(pageWidth, cell->colSpan, block.table->columns) - 160));
                            if (cell->header)
                                rtf += "\\b0 ";
                        }
                        rtf += "\\cell ";
                    }
                    rtf += "\\row ";
                }
                rtf += block.table->continues ? "}" : "\\pard\\par}";
                streamRtf((LONG)block.start, (LONG)(block.start + block.length), rtf);
            } else if (block.kind == Kind::Table) {
                size_t first = i;
                while (first && document.blocks[first - 1].kind == Kind::Table &&
                       !document.blocks[first - 1].table)
                    --first;
                std::string rtf = "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0 Segoe UI;}{\\f1 Consolas;}}\\fs22 ";
                int pageWidth =
                    MulDiv(GetDeviceCaps(printer, HORZRES), 1440, GetDeviceCaps(printer, LOGPIXELSX)) - 1440;
                for (size_t row = first; row <= i; ++row) {
                    auto &b = document.blocks[row];
                    rtf += "\\trowd\\trgaph80 ";
                    for (size_t c = 0; c < b.cells.size(); ++c)
                        rtf += "\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10\\clbrdrb\\brdrs\\brdrw10\\"
                               "clbrdrr\\brdrs\\brdrw10\\cellx" +
                               std::to_string((c + 1) * pageWidth / std::max<size_t>(1, b.cells.size()));
                    for (auto &cell : b.cells) {
                        rtf += "\\pard\\intbl";
                        rtf += cell.align == 3 ? "\\qr " : cell.align == 2 ? "\\qc " : "\\ql ";
                        if (b.header)
                            rtf += "\\b ";
                        rtf += cellRtf(cell.start, cell.length, cell.content, b.runs,
                                       std::max(1, pageWidth / (int)b.cells.size() - 160));
                        if (b.header)
                            rtf += "\\b0 ";
                        rtf += "\\cell ";
                    }
                    rtf += "\\row ";
                }
                rtf += "\\pard\\par}";
                streamRtf((LONG)document.blocks[first].start, (LONG)(block.start + block.length), rtf);
                i = first;
            } else if (block.image && block.image->icons) {
                for (auto &icon : std::views::reverse(*block.image->icons))
                    streamRtf((LONG)icon.start, (LONG)(icon.start + icon.length),
                              "{\\rtf1 " + imageRtf(icon, INT_MAX) + "}");
            } else if ((block.kind == Kind::Image && block.image) ||
                       (block.image && block.image->inlineImages)) {
                std::string imagesRtf = "{\\rtf1 ";
                if (block.image->inlineImages)
                    for (auto &image : *block.image->inlineImages) {
                        imagesRtf += imageRtf(image, INT_MAX);
                        imagesRtf += " ";
                    }
                else
                    imagesRtf += imageRtf(block, INT_MAX);
                imagesRtf += "}";
                streamRtf((LONG)block.start, (LONG)(block.start + block.length), imagesRtf);
            }
        }
        DOCINFOW info{sizeof(info)};
        active();
        info.lpszDocName = L"Voltura Markdown";
        info.lpszOutput = pdf.empty() ? nullptr : pdf.c_str();
        if (StartDocW(printer, &info) <= 0)
            throw std::runtime_error("Printing was cancelled or the printer could not start.");
        started = true;
        int x = GetDeviceCaps(printer, LOGPIXELSX), y = GetDeviceCaps(printer, LOGPIXELSY);
        FORMATRANGE page{};
        page.hdc = page.hdcTarget = printer;
        page.rcPage = {0, 0, MulDiv(GetDeviceCaps(printer, HORZRES), 1440, x),
                       MulDiv(GetDeviceCaps(printer, VERTRES), 1440, y)};
        page.rc = {720, 720, page.rcPage.right - 720, page.rcPage.bottom - 720};
        page.chrg = {0, -1};
        if (page.rc.right <= page.rc.left || page.rc.bottom <= page.rc.top)
            throw std::runtime_error("The selected paper is too small.");
        GETTEXTLENGTHEX length{GTL_NUMCHARS, 1200};
        auto total = (LONG)SendMessageW(text, EM_GETTEXTLENGTHEX, (WPARAM)&length, 0);
        while (page.chrg.cpMin < total) {
            active();
            if (StartPage(printer) <= 0)
                throw std::runtime_error("Could not start a printed page.");
            LONG next = (LONG)SendMessageW(text, EM_FORMATRANGE, TRUE, (LPARAM)&page);
            if (EndPage(printer) <= 0 || next <= page.chrg.cpMin)
                throw std::runtime_error("Could not print this page.");
            page.chrg.cpMin = next;
        }
        if (EndDoc(printer) <= 0)
            throw std::runtime_error("Could not finish the print job.");
        started = false;
        SendMessageW(text, EM_FORMATRANGE, FALSE, 0);
        DestroyWindow(text);
        FreeLibrary(library);
    } catch (...) {
        if (started)
            AbortDoc(printer);
        if (text)
            DestroyWindow(text);
        FreeLibrary(library);
        throw;
    }
}
std::filesystem::path copyImageAsset(const std::filesystem::path &source,
                                     const std::filesystem::path &document) {
    if (document.empty())
        throw std::runtime_error("Save the Markdown file before adding managed images.");
    auto ext = source.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), towlower);
    if (ext != L".png" && ext != L".jpg" && ext != L".jpeg" && ext != L".gif" && ext != L".svg" &&
        ext != L".webp" && ext != L".bmp")
        throw std::runtime_error("Choose a PNG, JPEG, GIF, SVG, WebP, or BMP image.");
    if (std::filesystem::file_size(source) > 64 * 1024 * 1024)
        throw std::runtime_error("Choose an image smaller than 64 MiB.");
    auto folder =
        std::filesystem::absolute(document).parent_path() / (document.stem().wstring() + L".assets");
    std::filesystem::create_directories(folder);
    auto name = source.filename();
    for (unsigned n = 0; n < 10000; ++n) {
        auto target =
            folder / (n ? source.stem().wstring() + L"-" + std::to_wstring(n) + ext : name.wstring());
        std::error_code ec;
        if (std::filesystem::copy_file(source, target, std::filesystem::copy_options::none, ec))
            return target;
        if (ec != std::errc::file_exists)
            throw std::runtime_error("Could not copy the image into the assets folder.");
    }
    throw std::runtime_error("Too many images share this filename.");
}
} // namespace vm
