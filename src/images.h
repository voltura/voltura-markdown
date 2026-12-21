#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>
#ifdef VMD_TESTING
#include <functional>
#endif
namespace vm {
struct Image {
    std::vector<unsigned char> pixels;
    unsigned width = 0, height = 0;
    bool ready = false, failed = false;
    // Retain vector source for asynchronous rerasterization without another read/download.
    std::shared_ptr<const std::vector<unsigned char>> svgSource;
};
// Explicit export jobs reuse the reader's bounded decoders, off the UI thread.
Image imageForExport(const std::wstring &url, const std::wstring &base, const std::atomic_bool &cancel);
class Images {
    struct State;
    std::shared_ptr<State> state;

  public:
    explicit Images(HWND hwnd);
    Images(const Images &) = delete;
    Images &operator=(const Images &) = delete;
#ifdef VMD_TESTING
    Images(HWND hwnd, std::function<Image(const std::wstring &, const std::atomic_bool &)> loader);
#endif
    ~Images();
    void cancelPending(bool clearCache = false);
    std::shared_ptr<Image> get(const std::wstring &url, const std::wstring &base);
    std::shared_ptr<Image> raster(const std::shared_ptr<Image> &image, float pixelWidth, float pixelHeight,
                                  bool *pending = nullptr);
};
} // namespace vm
