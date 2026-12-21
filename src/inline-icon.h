#pragma once
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/implements.h>

namespace vm {
// DirectWrite lays out the alt text as a single object. The renderer draws
// the bitmap in that object's final box, so hit testing, selection and bidi
// order all use the same positions, including inside rich table cells.
class IconSpace final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IDWriteInlineObject> {
    DWRITE_INLINE_OBJECT_METRICS metrics;

  public:
    IconSpace(float width, float height) : metrics{width, height, height * .8f, FALSE} {}
    HRESULT STDMETHODCALLTYPE Draw(void *, IDWriteTextRenderer *, FLOAT, FLOAT, BOOL, BOOL,
                                   IUnknown *) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS *out) override {
        *out = metrics;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS *out) override {
        *out = {};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION *before,
                                                 DWRITE_BREAK_CONDITION *after) override {
        *before = *after = DWRITE_BREAK_CONDITION_NEUTRAL;
        return S_OK;
    }
};

struct InlineIcon {
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    UINT32 offset;
    float height;
    D2D1_RECT_F bounds{};
    void position(IDWriteTextLayout &layout) {
        float x = 0, y = 0;
        DWRITE_HIT_TEST_METRICS m{};
        if (SUCCEEDED(layout.HitTestTextPosition(offset, FALSE, &x, &y, &m))) {
            float top = m.top + (m.height - height) / 2;
            bounds = D2D1::RectF(m.left, top, m.left + m.width, top + height);
        }
    }
    void draw(ID2D1RenderTarget &target, float x, float y) const {
        target.DrawBitmap(bitmap.Get(),
                          D2D1::RectF(x + bounds.left, y + bounds.top, x + bounds.right, y + bounds.bottom));
    }
};
} // namespace vm
