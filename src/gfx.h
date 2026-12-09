// Drawing for Chrono 2: Direct3D 11 + Direct2D on a DirectComposition swap chain with
// premultiplied alpha, so the window is a transparent overlay over the desktop (WS_EX_NOREDIRECTIONBITMAP),
// like the v1 viewer's transparent WebView2 window. Everything is laid out in DIPs (CSS pixels).
#pragma once

#include "common.h"

#include <map>
#include <unordered_map>

// A rounded rectangle; a circle when radius is half its (square) size.
struct Shape {
  float w = 0, h = 0, r = 0;
  bool operator<(const Shape& o) const {
    return std::tie(w, h, r) < std::tie(o.w, o.h, o.r);
  }
};

// A CSS box-shadow: offset, blur radius (σ is half of it, as in CSS), spread and color.
struct BoxShadow {
  float x, y, blur, spread;
  D2D1_COLOR_F color;
  bool inset = false;
};

// Something drawn once into a bitmap (an icon, a label, a bubble's shadows). `pad` is the room
// around the content's box (for shadows); `w`/`h` are the content's size in DIPs.
struct Baked {
  ComPtr<ID2D1Bitmap1> bmp;
  float w = 0, h = 0, pad = 0;
  float bw = 0, bh = 0;  // the bitmap's own size in DIPs (whole pixels, so a little over w + 2 pad)
  explicit operator bool() const { return bmp != nullptr; }
};

struct GradientStop {
  float pos;
  D2D1_COLOR_F color;
};

enum class Weight { Regular = 400, Semibold = 600, Bold = 700 };

class Gfx {
 public:
  bool init(HWND hwnd);
  void resize(UINT widthPx, UINT heightPx);
  void setDpi(float dpi);
  float dpi() const { return dpi_; }
  float scale() const { return dpi_ / 96.f; }
  float widthDip() const { return width_ / scale(); }
  float heightDip() const { return height_ / scale(); }
  // The whole window's opacity (DirectComposition), for the viewer's fade-out.
  void setOpacity(float opacity);

  // A frame: draw the scene (everything the glass blurs) between beginScene/endScene, then the
  // glass and chrome on top, then present. False when the device was lost (call init again).
  // part: only that box is drawn again, over the frame before, and only it is told to Windows as
  // changed (a window at rest with one thing moving in it).
  bool beginFrame(const RectF* part = nullptr);
  void beginScene();
  // The backdrop: blurred by `blur` (CSS px) and saturated by `saturation`.
  void endScene(bool needBackdrop, float blur = 24, float saturation = 1.5f);
  // The backdrop of what the scene holds so far, leaving the scene open to draw more into it.
  void blurScene(float blur = 24, float saturation = 1.5f);
  bool endFrame(bool wait = true);  // wait: in step with the screen (the last window of a round)
  void dropFrame();  // ends a frame that is not to show
  void finish();  // waits for the card to have drawn everything (to measure it)
  static inline bool unpaced = false;  // (CHRONO2_BENCH: frames never wait for the screen)
  bool lost() const { return lost_; }
  // Test mode: the next frame is also saved as a PNG, over a plain gray in place of the desktop.
  // Saves the next frame, over the shots' plain gray, or with its alpha (to lay windows together).
  bool capturing() const { return !capture_.empty(); }
  void captureNext(const std::wstring& path, bool alpha = false) { capture_ = path, captureAlpha_ = alpha; }

  ID2D1DeviceContext5* dc() const { return dc_.Get(); }
  ID2D1Factory6* factory() const { return factory_.Get(); }
  IDWriteFactory6* dwrite() const { return dwrite_.Get(); }
  // The card this window draws with, and a texture shared by another device on it (a video's frame,
  // which has no transparency, or a photo).
  LUID adapter() const;
  ComPtr<ID2D1Bitmap1> shared(HANDLE handle, bool alpha = false);
  // What draws on the same card outside Direct2D, and a texture of its own as a (premultiplied) bitmap.
  ID3D11Device* device() const { return d3d_.Get(); }
  ComPtr<ID2D1Bitmap1> wrap(ID3D11Texture2D* texture);
  UINT maxBitmapSize() const { return dc_ ? dc_->GetMaximumBitmapSize() : 4096; }

  // Brushes and geometry.
  ID2D1SolidColorBrush* solid(D2D1_COLOR_F c);
  ComPtr<ID2D1LinearGradientBrush> linear(const RectF& box, float cssDeg,
                                          std::initializer_list<GradientStop> stops,
                                          float opacity = 1);
  // A CSS `radial-gradient(circle at cx cy, ...)` sized to the farthest corner.
  ComPtr<ID2D1RadialGradientBrush> radialCircle(const RectF& box, float cxFrac, float cyFrac,
                                                std::initializer_list<GradientStop> stops,
                                                float opacity = 1, bool closestSide = false);
  // A CSS `radial-gradient(ellipse rx ry at cx cy, ...)`, in DIPs.
  ComPtr<ID2D1RadialGradientBrush> radialEllipse(float cx, float cy, float rx, float ry,
                                                 std::initializer_list<GradientStop> stops,
                                                 float opacity = 1);
  ComPtr<ID2D1RoundedRectangleGeometry> shapeGeometry(const Shape& s, float inflate = 0,
                                                      float dx = 0, float dy = 0);
  // The blurred, saturated copy of the scene, to fill glass with (`backdrop-filter`).
  ID2D1BitmapBrush1* backdrop();

  // Baking, with caches that live until the DPI, the theme or the device change.
  Baked bake(float w, float h, float pad, const std::function<void(ID2D1DeviceContext5*)>& draw);
  Baked shadows(const Shape& s, const std::vector<BoxShadow>& list);  // outer and inset alike
  Baked icon(const char* id, float size, D2D1_COLOR_F color, bool filled, bool shadow);
  Baked text(const std::wstring& s, float size, Weight weight, D2D1_COLOR_F color, bool shadow,
             bool tabular = false, float maxWidth = 0, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
             float lineHeight = 0);
  // One line, cut with "…" past `maxWidth` (0: never cut).
  Baked label(const std::wstring& s, float size, Weight weight, D2D1_COLOR_F color, float maxWidth = 0,
              bool tabular = false);
  // A video's subtitle: centered lines within `maxWidth`, some of it slanted, on a dark glow (only
  // the last one is kept, as they are large and don't come back).
  Baked caption(const std::wstring& s, const std::vector<DWRITE_TEXT_RANGE>& slanted, float size, float maxWidth);
  // A PNG (or any picture WIC reads) from memory, at 96 DPI: its pixels are its DIPs.
  ComPtr<ID2D1Bitmap1> picture(const void* data, size_t size);
  // A soft rectangle shadow of any size (nine-slice of a cached blurred square).
  void rectShadow(const RectF& r, float blur, D2D1_COLOR_F color, float opacity = 1);
  void draw(const Baked& b, float x, float y, float opacity = 1);
  void clearCaches();

  ComPtr<IDWriteTextLayout> layout(const std::wstring& s, float size, Weight weight,
                                   float maxWidth = 100000, bool tabular = false,
                                   DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                                   float lineHeight = 0);
  float textWidth(const std::wstring& s, float size, Weight weight, bool tabular = false);
  // A text's size as `layout` lays it out, kept: a layout takes a fifth of a millisecond to make, and
  // a window measures its texts on every mouse move.
  struct TextSize {
    float width = 0, height = 0;
    int lines = 0;
  };
  TextSize measure(const std::wstring& s, float size, Weight weight, float maxWidth = 100000, float lineHeight = 0);

  ComPtr<ID2D1Bitmap1> newBitmap(UINT w, UINT h, bool target, const void* data = nullptr,
                                 UINT stride = 0);

 private:
  bool createDevice();
  void createTargets();
  ComPtr<ID2D1GradientStopCollection> stops(std::initializer_list<GradientStop> list, float opacity);
  ComPtr<IDWriteTextFormat> format(float size, Weight weight);
  void dropText();

  HWND hwnd_ = nullptr;
  UINT width_ = 1, height_ = 1;
  float dpi_ = 96;
  bool lost_ = false;
  bool part_ = false;  // this frame draws only `changed_`
  RECT changed_{};     // in pixels
  int stale_ = 2;      // how many of the swap chain's buffers still lack the last whole frame
  std::wstring capture_;
  bool captureAlpha_ = false;
  void save(const std::wstring& path);

  ComPtr<ID3D11Device> d3d_;
  ComPtr<IDXGISwapChain1> swap_;
  ComPtr<ID2D1Factory6> factory_;
  ComPtr<ID2D1Device5> device_;
  ComPtr<ID2D1DeviceContext5> dc_;
  ComPtr<IDWriteFactory6> dwrite_;
  ComPtr<IDWriteFontCollection2> fonts_;
  bool variable_ = false;  // Segoe UI Variable is installed
  ComPtr<IDCompositionDesktopDevice> dcomp_;
  ComPtr<IDCompositionTarget> dcompTarget_;
  ComPtr<IDCompositionVisual2> visual_;
  ComPtr<IDCompositionVisual2> root_, mask_;  // the two layers the window is made of (endFrame)
  ComPtr<ID2D1Bitmap1> out_;                  // the swap chain's buffer: the frame and its alpha
  ComPtr<ID2D1Effect> alphaFx_;
  void layLayers();
  bool relay_ = false;  // the window changed size: lay the layers again with the next frame

  ComPtr<ID2D1Bitmap1> backbuffer_, scene_, blurred_;
  ComPtr<ID2D1Effect> scaleFx_, blurFx_, saturateFx_;
  ComPtr<ID2D1BitmapBrush1> backdropBrush_;
  ComPtr<ID2D1SolidColorBrush> solid_;

  std::map<std::string, ComPtr<ID2D1GradientStopCollection>> stopCache_;
  std::map<std::string, Baked> bakeCache_;
  std::string captionKey_;
  Baked caption_;
  std::map<std::pair<float, int>, ComPtr<IDWriteTextFormat>> formatCache_;
  std::map<std::tuple<std::wstring, float, int, bool>, float> widthCache_;
  std::map<std::tuple<std::wstring, float, int, float, float>, TextSize> sizeCache_;
};
