#include "gfx.h"

#include "anim.h"

#include <dxgi1_4.h>
#include <shlwapi.h>

#include <cstdio>

namespace {

std::string key(const char* fmt, ...) {
  char buf[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof buf, fmt, args);
  va_end(args);
  return buf;
}

std::string colorKey(D2D1_COLOR_F c) {
  return key("%.3f,%.3f,%.3f,%.3f", c.r, c.g, c.b, c.a);
}

std::string hex(D2D1_COLOR_F c) {
  return key("#%02x%02x%02x", int(c.r * 255 + .5f), int(c.g * 255 + .5f), int(c.b * 255 + .5f));
}

// Every bitmap here: BGRA, premultiplied.
D2D1_PIXEL_FORMAT premultiplied() {
  return D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
}

// The room baked around a drawing: enough for its drop shadow, or a pixel for its smoothed edge.
float roomFor(bool shadow) { return shadow ? 4.f : 1.f; }

// The plain gray a test shot puts in place of the desktop.
constexpr int kShotGray = 0x6b;

// A lost device: seconds between two tries to make it again, and how long the graphics card is given
// to come back before the processor draws in its place.
constexpr double kRestartEvery = 0.25, kCardComesBack = 2;

// How many entries a cache keeps before it starts over (the baked one only drops its texts).
constexpr size_t kStopsKept = 400, kWidthsKept = 500, kSizesKept = 1000;
constexpr size_t kBakedBeforeText = 600, kBakedBeforeLabel = 900;

struct IconData {
  const char* id;
  const char* svg;
};
#define ICON(name, svg) {#name, svg},
const IconData kIcons[] = {
#include "icons.inc"
};
#undef ICON

}  // namespace

void logLine(const char* fmt, ...) {
  static const bool on = GetEnvironmentVariableA("CHRONO_LOG", nullptr, 0) > 0;
  if (!on) return;
  char path[MAX_PATH];
  GetTempPathA(MAX_PATH, path);
  strcat_s(path, "chrono2.log");
  FILE* f = nullptr;
  if (fopen_s(&f, path, "a") || !f) return;
  va_list args;
  va_start(args, fmt);
  vfprintf(f, fmt, args);
  va_end(args);
  fputc('\n', f);
  fclose(f);
}

std::wstring winError(DWORD code) {
  wchar_t* text = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                 code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::wstring s = text ? text : L"";
  if (text) LocalFree(text);
  while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
  return s.empty() ? L"error " + std::to_wstring(code) : s;
}

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

bool Gfx::init(HWND hwnd) {
  hwnd_ = hwnd;
  lost_ = false;
  RECT rc;
  GetClientRect(hwnd, &rc);
  width_ = std::max<UINT>(1, rc.right - rc.left);
  height_ = std::max<UINT>(1, rc.bottom - rc.top);
  if (!createDevice()) return false;
  createTargets();
  return true;
}

bool Gfx::restart() {
  const double t = now();
  if (t < retryAt_) return false;
  if (!lostSince_) lostSince_ = t;
  if (init(hwnd_)) {
    lostSince_ = 0;
    return true;
  }
  lost_ = true;
  retryAt_ = now() + kRestartEvery;
  return false;
}

DWORD Gfx::msUntilRestart() const { return DWORD(std::ceil(std::max(0., retryAt_ - now()) * 1000)); }

LUID Gfx::adapter() const {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> card;
  DXGI_ADAPTER_DESC d{};
  if (d3d_ && SUCCEEDED(d3d_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&card))) card->GetDesc(&d);
  return d.AdapterLuid;
}

ComPtr<ID2D1Bitmap1> Gfx::shared(HANDLE handle, bool alpha) {
  ComPtr<IDXGISurface> surface;
  ComPtr<ID2D1Bitmap1> bitmap;
  if (dc_ && SUCCEEDED(d3d_->OpenSharedResource(handle, IID_PPV_ARGS(&surface))))
    dc_->CreateBitmapFromDxgiSurface(
        surface.Get(),
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                alpha ? premultiplied()
                                      : D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
        &bitmap);
  return bitmap;
}

ComPtr<ID2D1Bitmap1> Gfx::wrap(ID3D11Texture2D* texture) {
  ComPtr<IDXGISurface> surface;
  ComPtr<ID2D1Bitmap1> bitmap;
  if (SUCCEEDED(texture->QueryInterface(IID_PPV_ARGS(&surface))))
    dc_->CreateBitmapFromDxgiSurface(
        surface.Get(),
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, premultiplied()),
        &bitmap);
  return bitmap;
}

// The graphics card, or Windows' own drawing with the processor where there is none. A card just
// lost takes a moment to come back: only past it does the slower one take its place, for good.
ComPtr<ID3D11Device> Gfx::makeCard() const {
  const auto make = [](D3D_DRIVER_TYPE type) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    ComPtr<ID3D11Device> device;
    D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
                      D3D11_SDK_VERSION, &device, nullptr, nullptr);
    return device;
  };
  if (noCard) return make(D3D_DRIVER_TYPE_WARP);
  if (auto card = make(D3D_DRIVER_TYPE_HARDWARE)) return card;
  if (lostSince_ && now() - lostSince_ < kCardComesBack) return nullptr;
  return make(D3D_DRIVER_TYPE_WARP);
}

bool Gfx::createDevice() {
  // While there is no other, the lost one stays: what uses it between two tries fails, and no more.
  ComPtr<ID3D11Device> card = makeCard();
  if (!card) return false;
  releaseDevice();
  d3d_ = card;

  ComPtr<IDXGIDevice> dxgi;
  d3d_.As(&dxgi);
  // What shows is the latest, not up to three frames behind the mouse.
  ComPtr<IDXGIDevice1> queue;
  if (SUCCEEDED(d3d_.As(&queue))) queue->SetMaximumFrameLatency(1);
  if (!createSwapChain(dxgi.Get()) || !createContext(dxgi.Get())) return false;
  findFonts();
  if (!createComposition(dxgi.Get())) return false;
  createBackdropEffects();
  dc_->CreateSolidColorBrush(kClear, &solid_);
  return true;
}

void Gfx::releaseDevice() {
  clearCaches();
  backbuffer_.Reset();
  scene_.Reset();
  blurred_.Reset();
  backdropBrush_.Reset();
  solid_.Reset();
  stopCache_.clear();
  dc_.Reset();
  device_.Reset();
  swap_.Reset();
  out_.Reset();
  alphaFx_.Reset();
  mask_.Reset();
  root_.Reset();
  visual_.Reset();
  dcompTarget_.Reset();
  dcomp_.Reset();
  d3d_.Reset();
}

bool Gfx::createSwapChain(IDXGIDevice* dxgi) {
  ComPtr<IDXGIFactory2> dxgiFactory;
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgiFactory)))) return false;
  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = width_ * 2;  // the picture and, beside it, its alpha as a color (see endFrame)
  desc.Height = height_;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = kSwapBuffers;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
  return SUCCEEDED(dxgiFactory->CreateSwapChainForComposition(dxgi, &desc, nullptr, &swap_));
}

bool Gfx::createContext(IDXGIDevice* dxgi) {
  if (!factory_) {
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory6), &opts,
                                 &factory_)))
      return false;
  }
  if (FAILED(factory_->CreateDevice(dxgi, &device_))) return false;
  if (FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_))) return false;
  dc_->SetUnitMode(D2D1_UNIT_MODE_DIPS);
  dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  return true;
}

void Gfx::findFonts() {
  if (dwrite_) return;
  DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory6),
                      reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
  dwrite_->GetSystemFontCollection(FALSE, DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, &fonts_);
  UINT32 index;
  BOOL exists = FALSE;
  if (fonts_) fonts_->FindFamilyName(L"Segoe UI Variable", &index, &exists);
  variable_ = exists;
}

// DirectComposition: the swap chain is the window's only content.
bool Gfx::createComposition(IDXGIDevice* dxgi) {
  if (FAILED(DCompositionCreateDevice3(dxgi, IID_PPV_ARGS(&dcomp_)))) return false;
  if (FAILED(dcomp_->CreateTargetForHwnd(hwnd_, TRUE, &dcompTarget_))) return false;
  if (FAILED(dcomp_->CreateVisual(&visual_))) return false;
  // The window is two layers made of the same swap chain, and neither trusts its alpha channel
  // (see endFrame): under, black with the alpha read from the right half's red; over it, the
  // left half's colors added. Together they are the picture over the desktop, as before.
  ComPtr<IDCompositionDevice3> fx;
  ComPtr<IDCompositionColorMatrixEffect> add, cover;
  if (FAILED(dcomp_.As(&fx)) || FAILED(fx->CreateColorMatrixEffect(&add)) || FAILED(fx->CreateColorMatrixEffect(&cover)) ||
      FAILED(dcomp_->CreateVisual(&root_)) || FAILED(dcomp_->CreateVisual(&mask_)))
    return false;
  const D2D1_MATRIX_5X4_F colors = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  const D2D1_MATRIX_5X4_F alpha = {0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  add->SetMatrix(colors);
  add->SetAlphaMode(D2D1_COLORMATRIX_ALPHA_MODE_STRAIGHT);
  cover->SetMatrix(alpha);
  cover->SetAlphaMode(D2D1_COLORMATRIX_ALPHA_MODE_STRAIGHT);
  visual_->SetContent(swap_.Get());
  visual_->SetEffect(add.Get());
  mask_->SetContent(swap_.Get());
  mask_->SetEffect(cover.Get());
  root_->AddVisual(mask_.Get(), FALSE, nullptr);
  root_->AddVisual(visual_.Get(), TRUE, mask_.Get());
  dcompTarget_->SetRoot(root_.Get());
  layLayers();
  dcomp_->Commit();
  return true;
}

// The glass's backdrop-filter: scaled down, blurred and saturated (blurScene).
void Gfx::createBackdropEffects() {
  dc_->CreateEffect(CLSID_D2D1Scale, &scaleFx_);
  dc_->CreateEffect(CLSID_D2D1GaussianBlur, &blurFx_);
  dc_->CreateEffect(CLSID_D2D1Saturation, &saturateFx_);
  blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_SPEED);
  scaleFx_->SetValue(D2D1_SCALE_PROP_INTERPOLATION_MODE, D2D1_SCALE_INTERPOLATION_MODE_LINEAR);
  scaleFx_->SetValue(D2D1_SCALE_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
  blurFx_->SetInputEffect(0, scaleFx_.Get());
  saturateFx_->SetInputEffect(0, blurFx_.Get());
  saturateFx_->SetValue(D2D1_SATURATION_PROP_SATURATION, 1.5f);
}

void Gfx::createTargets() {
  dc_->SetTarget(nullptr);
  backbuffer_.Reset();
  out_.Reset();
  ComPtr<IDXGISurface> surface;
  swap_->GetBuffer(0, IID_PPV_ARGS(&surface));
  const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                             premultiplied(), dpi_, dpi_);
  stale_ = kSwapBuffers;
  dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &out_);
  // The frame is drawn here, and endFrame lays it out in the swap chain.
  const auto own = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, premultiplied(), dpi_, dpi_);
  dc_->CreateBitmap(D2D1::SizeU(width_, height_), nullptr, 0, &own, &backbuffer_);
  if (!alphaFx_) {
    dc_->CreateEffect(CLSID_D2D1ColorMatrix, &alphaFx_);
    // Gray with the alpha's level, opaque.
    const D2D1_MATRIX_5X4_F m = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1};
    alphaFx_->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m);
    alphaFx_->SetValue(D2D1_COLORMATRIX_PROP_ALPHA_MODE, D2D1_COLORMATRIX_ALPHA_MODE_STRAIGHT);
  }
  alphaFx_->SetInput(0, backbuffer_.Get());
  scene_ = newBitmap(width_, height_, true);
  blurred_ = newBitmap(std::max<UINT>(1, width_ / kBackdropShrink), std::max<UINT>(1, height_ / kBackdropShrink), true);
  backdropBrush_.Reset();
  dc_->SetDpi(dpi_, dpi_);
}

void Gfx::resize(UINT w, UINT h) {
  w = std::max<UINT>(1, w);
  h = std::max<UINT>(1, h);
  if (w == width_ && h == height_) return;
  width_ = w;
  height_ = h;
  if (!swap_ || !dc_) return;
  dc_->SetTarget(nullptr);
  backbuffer_.Reset();
  out_.Reset();
  if (alphaFx_) alphaFx_->SetInput(0, nullptr);
  scene_.Reset();
  blurred_.Reset();
  backdropBrush_.Reset();
  if (FAILED(swap_->ResizeBuffers(0, w * 2, h, DXGI_FORMAT_UNKNOWN, 0))) {
    lost_ = true;
    return;
  }
  createTargets();
  // The layers take the new size with the first frame drawn at it (endFrame). Left for no one to
  // apply, the window kept showing the size it was made with, its alpha read from the wrong place.
  relay_ = true;
}

void Gfx::setDpi(float dpi) {
  if (dpi == dpi_) return;
  dpi_ = dpi;
  clearCaches();
  if (dc_) createTargets();
}

void Gfx::layLayers() {
  // Each layer shows its half of the swap chain over the whole window.
  if (!mask_ || !visual_) return;
  const float w = float(width_), h = float(height_);
  visual_->SetClip(D2D1::RectF(0, 0, w, h));
  mask_->SetOffsetX(-w);
  mask_->SetClip(D2D1::RectF(w, 0, w * 2, h));
}

void Gfx::setOpacity(float opacity) {
  if (!root_) return;
  ComPtr<IDCompositionVisual3> v3;
  if (SUCCEEDED(root_.As(&v3))) {
    v3->SetOpacity(opacity);
    dcomp_->Commit();
  }
}

ComPtr<ID2D1Bitmap1> Gfx::newBitmap(UINT w, UINT h, bool target, const void* data, UINT stride) {
  ComPtr<ID2D1Bitmap1> bmp;
  const auto props = D2D1::BitmapProperties1(target ? D2D1_BITMAP_OPTIONS_TARGET : D2D1_BITMAP_OPTIONS_NONE,
                                             premultiplied(), dpi_, dpi_);
  dc_->CreateBitmap(D2D1::SizeU(std::max<UINT>(1, w), std::max<UINT>(1, h)), data, stride, props,
                    &bmp);
  return bmp;
}

bool Gfx::beginFrame(const RectF* part) {
  if (lost_ || !dc_) return false;
  dc_->SetTarget(backbuffer_.Get());
  dc_->SetDpi(dpi_, dpi_);
  dc_->BeginDraw();
  dc_->SetTransform(D2D1::Matrix3x2F::Identity());
  part_ = part != nullptr;
  if (part_) {
    // On whole pixels, so the clip's edge leaves the rest of the frame before as it was.
    const float s = scale();
    const D2D1_SIZE_U size = backbuffer_->GetPixelSize();
    changed_ = {std::max(0L, LONG(std::floor(part->x * s))), std::max(0L, LONG(std::floor(part->y * s))),
                std::min(LONG(size.width), LONG(std::ceil(part->right() * s))),
                std::min(LONG(size.height), LONG(std::ceil(part->bottom() * s)))};
    dc_->PushAxisAlignedClip(D2D1::RectF(changed_.left / s, changed_.top / s, changed_.right / s, changed_.bottom / s),
                             D2D1_ANTIALIAS_MODE_ALIASED);
  }
  dc_->Clear(kClear);
  return true;
}

void Gfx::beginScene() {
  dc_->SetTarget(scene_.Get());
  dc_->Clear(kClear);
}

void Gfx::blurScene(float blur, float saturation) {
  // backdrop-filter: blur(24px) saturate(1.5), worked out at a quarter of the size.
  const float shrink = 1.f / kBackdropShrink;
  D2D1::Matrix3x2F world;
  dc_->GetTransform(&world);
  dc_->SetTransform(D2D1::Matrix3x2F::Identity());
  // (Without it, what came after a high-quality bitmap was missing from the blurred copy.)
  dc_->Flush();
  dc_->SetTarget(blurred_.Get());
  dc_->Clear(kClear);
  scaleFx_->SetInput(0, scene_.Get());
  scaleFx_->SetValue(D2D1_SCALE_PROP_SCALE, D2D1::Vector2F(shrink, shrink));
  blurFx_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blur * shrink);
  saturateFx_->SetValue(D2D1_SATURATION_PROP_SATURATION, saturation);
  dc_->DrawImage(saturateFx_.Get());
  dc_->SetTarget(scene_.Get());
  dc_->SetTransform(world);
}

void Gfx::endScene(bool needBackdrop, float blur, float saturation) {
  if (needBackdrop) blurScene(blur, saturation);
  dc_->SetTransform(D2D1::Matrix3x2F::Identity());
  dc_->SetTarget(backbuffer_.Get());
  dc_->DrawBitmap(scene_.Get(), nullptr, 1, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
}

ID2D1BitmapBrush1* Gfx::backdrop() {
  if (!backdropBrush_) {
    dc_->CreateBitmapBrush(blurred_.Get(),
                           D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                        D2D1_INTERPOLATION_MODE_LINEAR),
                           &backdropBrush_);
  }
  // The brush follows the screen, whatever transform the glass is drawn with.
  D2D1::Matrix3x2F world;
  dc_->GetTransform(&world);
  D2D1::Matrix3x2F inverse = world;
  inverse.Invert();
  backdropBrush_->SetTransform(D2D1::Matrix3x2F::Scale(float(kBackdropShrink), float(kBackdropShrink)) * inverse);
  return backdropBrush_.Get();
}

bool Gfx::endFrame(bool wait) {
  if (part_) dc_->PopAxisAlignedClip();
  if (dc_->EndDraw() == D2DERR_RECREATE_TARGET) {
    lost_ = true;
    return false;
  }
  if (!capture_.empty()) {
    save(capture_);
    capture_.clear();
  }
  // A frame that drew a part of the window copies only that part, once each of the swap chain's
  // two buffers has had the whole frame it was drawn over: thirty frames a second of a window at
  // rest then cost the graphics card a strip, not the window twice.
  const bool part = std::exchange(part_, false) && changed_.right > changed_.left && changed_.bottom > changed_.top;
  const bool strip = part && stale_ == 0;
  if (!part) stale_ = kSwapBuffers;
  else if (stale_ > 0) stale_--;
  if (!layOut(strip)) return false;
  if (relay_) {
    relay_ = false;
    layLayers();
    dcomp_->Commit();
  }
  return present(part, wait);
}

// With NVIDIA's OpenGL loaded in Chrono (mpv draws videos with it) the driver takes Chrono for a
// game, and while its overlay shows (the Alt+Z notice, a dozen seconds at a time) whatever is
// presented reaches the desktop with its alpha channel at 0: the window showed added to what is
// behind it instead of over it. Loading that driver is enough, however OpenGL is made or used.
// So the alpha never travels as alpha: the frame goes in the left half and its alpha, as a
// gray, in the right half, and the window's two layers put them together again (createComposition).
// `strip`: only the part this frame drew. False when the device was lost.
bool Gfx::layOut(bool strip) {
  const D2D1_POINT_2U at{UINT32(changed_.left), UINT32(changed_.top)};
  const D2D1_RECT_U from{UINT32(changed_.left), UINT32(changed_.top), UINT32(changed_.right), UINT32(changed_.bottom)};
  const float s = scale();
  const D2D1_RECT_F half = strip ? D2D1::RectF(changed_.left / s, changed_.top / s, changed_.right / s, changed_.bottom / s)
                                 : D2D1::RectF(0, 0, widthDip(), heightDip());
  if (!out_ || FAILED(out_->CopyFromBitmap(strip ? &at : nullptr, backbuffer_.Get(), strip ? &from : nullptr)))
    return true;
  dc_->SetTarget(out_.Get());
  dc_->BeginDraw();
  dc_->SetTransform(D2D1::Matrix3x2F::Translation(widthDip(), 0));
  dc_->PushAxisAlignedClip(half, D2D1_ANTIALIAS_MODE_ALIASED);
  dc_->DrawImage(alphaFx_.Get(), nullptr, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
  dc_->PopAxisAlignedClip();
  dc_->SetTransform(D2D1::Matrix3x2F::Identity());
  if (dc_->EndDraw() == D2DERR_RECREATE_TARGET) {
    lost_ = true;
    return false;
  }
  return true;
}

// The buffer always holds the whole frame; a frame that drew a part of it tells Windows which,
// in both halves, so only that is put on screen again.
bool Gfx::present(bool part, bool wait) {
  const UINT interval = wait && !unpaced ? 1 : 0;
  HRESULT hr = E_FAIL;
  if (part) {
    const LONG w = LONG(backbuffer_->GetPixelSize().width);
    RECT rects[2] = {changed_, {changed_.left + w, changed_.top, changed_.right + w, changed_.bottom}};
    DXGI_PRESENT_PARAMETERS params{2, rects, nullptr, nullptr};
    hr = swap_->Present1(interval, 0, &params);
  }
  if (FAILED(hr) && hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET) hr = swap_->Present(interval, 0);
  if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
    lost_ = true;
    return false;
  }
  return true;
}

void Gfx::dropFrame() {
  if (std::exchange(part_, false)) dc_->PopAxisAlignedClip();
  if (dc_->EndDraw() == D2DERR_RECREATE_TARGET) lost_ = true;
}

// (Asleep: with no graphics card the drawing itself needs the processor.)
void Gfx::finish() {
  static const HANDLE drawn = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ComPtr<IDXGIDevice2> queue;
  if (d3d_ && SUCCEEDED(d3d_.As(&queue)) && SUCCEEDED(queue->EnqueueSetEvent(drawn))) WaitForSingleObject(drawn, INFINITE);
}

uint64_t Gfx::videoMemory() const {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> card;
  ComPtr<IDXGIAdapter3> counter;
  DXGI_QUERY_VIDEO_MEMORY_INFO local{};
  if (d3d_ && SUCCEEDED(d3d_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&card)) && SUCCEEDED(card.As(&counter)))
    counter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local);
  return local.CurrentUsage;
}

void Gfx::save(const std::wstring& path) {
  ComPtr<ID2D1Bitmap1> copy;
  const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                             premultiplied(), dpi_, dpi_);
  if (FAILED(dc_->CreateBitmap({width_, height_}, nullptr, 0, &props, &copy))) return;
  if (FAILED(copy->CopyFromBitmap(nullptr, backbuffer_.Get(), nullptr))) return;
  D2D1_MAPPED_RECT map;
  if (FAILED(copy->Map(D2D1_MAP_OPTIONS_READ, &map))) return;
  std::vector<BYTE> pixels = shotPixels(map);
  copy->Unmap();
  ComPtr<IWICImagingFactory> wic;
  CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  if (!wic || FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)))
    return;
  wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  encoder->CreateNewFrame(&frame, nullptr);
  frame->Initialize(nullptr);
  frame->SetSize(width_, height_);
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  frame->SetPixelFormat(&format);
  frame->WritePixels(height_, width_ * 4, UINT(pixels.size()), pixels.data());
  frame->Commit();
  encoder->Commit();
}

// The frame in straight BGRA: over the shots' gray, or with its own alpha.
std::vector<BYTE> Gfx::shotPixels(const D2D1_MAPPED_RECT& map) const {
  std::vector<BYTE> pixels(size_t(width_) * height_ * 4);
  for (UINT y = 0; y < height_; y++) {
    const BYTE* src = map.bits + size_t(y) * map.pitch;
    BYTE* dst = &pixels[size_t(y) * width_ * 4];
    for (UINT x = 0; x < width_; x++, src += 4, dst += 4) {
      const int a = src[3];
      if (captureAlpha_) {
        for (int c = 0; c < 3; c++) dst[c] = BYTE(a ? std::min(255, src[c] * 255 / a) : 0);
        dst[3] = BYTE(a);
        continue;
      }
      for (int c = 0; c < 3; c++) dst[c] = BYTE(std::min(255, src[c] + kShotGray * (255 - a) / 255));
      dst[3] = 255;
    }
  }
  return pixels;
}

ID2D1SolidColorBrush* Gfx::solid(D2D1_COLOR_F c) {
  solid_->SetColor(c);
  solid_->SetOpacity(1);
  return solid_.Get();
}

ComPtr<ID2D1GradientStopCollection> Gfx::stops(std::initializer_list<GradientStop> list,
                                               float opacity) {
  std::string k;
  for (auto& s : list) k += key("%.3f:", s.pos) + colorKey(withAlpha(s.color, opacity)) + ";";
  auto it = stopCache_.find(k);
  if (it != stopCache_.end()) return it->second;
  std::vector<D2D1_GRADIENT_STOP> v;
  for (auto& s : list) v.push_back({s.pos, withAlpha(s.color, opacity)});
  ComPtr<ID2D1GradientStopCollection1> coll;
  dc_->CreateGradientStopCollection(v.data(), (UINT32)v.size(), D2D1_COLOR_SPACE_SRGB,
                                    D2D1_COLOR_SPACE_SRGB, D2D1_BUFFER_PRECISION_8BPC_UNORM,
                                    D2D1_EXTEND_MODE_CLAMP,
                                    D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED, &coll);
  if (stopCache_.size() > kStopsKept) stopCache_.clear();
  stopCache_[k] = coll;
  return coll;
}

ComPtr<ID2D1LinearGradientBrush> Gfx::linear(const RectF& box, float deg,
                                             std::initializer_list<GradientStop> list,
                                             float opacity) {
  const float a = deg * 3.14159265f / 180.f;
  const float dx = std::sin(a), dy = -std::cos(a);
  const float len = std::fabs(box.w * dx) + std::fabs(box.h * dy);
  const D2D1_POINT_2F c{box.cx(), box.cy()};
  ComPtr<ID2D1LinearGradientBrush> brush;
  dc_->CreateLinearGradientBrush(
      D2D1::LinearGradientBrushProperties({c.x - dx * len / 2, c.y - dy * len / 2},
                                          {c.x + dx * len / 2, c.y + dy * len / 2}),
      stops(list, opacity).Get(), &brush);
  return brush;
}

ComPtr<ID2D1RadialGradientBrush> Gfx::radialCircle(const RectF& box, float cxFrac, float cyFrac,
                                                   std::initializer_list<GradientStop> list,
                                                   float opacity, bool closestSide) {
  const float cx = box.x + box.w * cxFrac, cy = box.y + box.h * cyFrac;
  float r;
  if (closestSide) {
    r = std::min({cx - box.x, box.right() - cx, cy - box.y, box.bottom() - cy});
  } else {
    const float fx = std::max(cx - box.x, box.right() - cx);
    const float fy = std::max(cy - box.y, box.bottom() - cy);
    r = std::sqrt(fx * fx + fy * fy);
  }
  ComPtr<ID2D1RadialGradientBrush> brush;
  dc_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({cx, cy}, {0, 0}, r, r),
                                 stops(list, opacity).Get(), &brush);
  return brush;
}

ComPtr<ID2D1RadialGradientBrush> Gfx::radialEllipse(float cx, float cy, float rx, float ry,
                                                    std::initializer_list<GradientStop> list,
                                                    float opacity) {
  ComPtr<ID2D1RadialGradientBrush> brush;
  dc_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({cx, cy}, {0, 0}, rx, ry),
                                 stops(list, opacity).Get(), &brush);
  return brush;
}

ComPtr<ID2D1RoundedRectangleGeometry> Gfx::shapeGeometry(const Shape& s, float inflate, float dx,
                                                         float dy) {
  ComPtr<ID2D1RoundedRectangleGeometry> g;
  const float r = std::max(0.f, s.r + inflate);
  factory_->CreateRoundedRectangleGeometry(
      D2D1::RoundedRect(D2D1::RectF(-inflate + dx, -inflate + dy, s.w + inflate + dx, s.h + inflate + dy),
                        r, r),
      &g);
  return g;
}

Baked Gfx::bake(float w, float h, float pad,
                const std::function<void(ID2D1DeviceContext5*)>& drawFn) {
  Baked b;
  b.w = w;
  b.h = h;
  b.pad = pad;
  const float s = scale();
  const UINT pw = (UINT)std::ceil((w + 2 * pad) * s), ph = (UINT)std::ceil((h + 2 * pad) * s);
  b.bmp = newBitmap(pw, ph, true);
  b.bw = pw / s;
  b.bh = ph / s;
  if (!b.bmp) return b;
  ComPtr<ID2D1Image> old;
  dc_->GetTarget(&old);
  D2D1::Matrix3x2F oldTransform;
  dc_->GetTransform(&oldTransform);
  dc_->SetTarget(b.bmp.Get());
  dc_->SetDpi(dpi_, dpi_);
  dc_->Clear(kClear);
  dc_->SetTransform(D2D1::Matrix3x2F::Translation(pad, pad));
  drawFn(dc_.Get());
  dc_->SetTarget(old.Get());
  dc_->SetTransform(oldTransform);
  return b;
}

Baked Gfx::shadows(const Shape& shape, const std::vector<BoxShadow>& list) {
  std::string k = key("shadow %.2f %.2f %.2f", shape.w, shape.h, shape.r);
  float pad = 2;
  for (auto& s : list) {
    k += key(" %d %.1f %.1f %.1f %.1f ", s.inset, s.x, s.y, s.blur, s.spread) + colorKey(s.color);
    if (!s.inset) pad = std::max(pad, std::fabs(s.x) + std::fabs(s.y) + s.blur * 1.6f + s.spread + 2);
  }
  pad = std::ceil(pad);
  auto it = bakeCache_.find(k);
  if (it != bakeCache_.end()) return it->second;

  auto body = shapeGeometry(shape);
  ComPtr<ID2D1Effect> blur;
  dc_->CreateEffect(CLSID_D2D1GaussianBlur, &blur);
  blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);

  // Each shadow on its own bitmap, then blurred into the result.
  auto layerOf = [&](const BoxShadow& s) {
    return bake(shape.w, shape.h, pad, [&](ID2D1DeviceContext5* dc) {
      if (s.inset) {
        // Everything but the hole (the box shrunk by the spread, moved by the offset).
        dc->FillRectangle(D2D1::RectF(-pad, -pad, shape.w + pad, shape.h + pad), solid(s.color));
        dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        dc->FillGeometry(shapeGeometry(shape, -s.spread, s.x, s.y).Get(), solid(kClear));
        dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
      } else {
        dc->FillGeometry(shapeGeometry(shape, s.spread, s.x, s.y).Get(), solid(s.color));
      }
    });
  };
  // The blur set on a shadow's layer, which it gives back to be kept until it is drawn.
  auto blurLayer = [&](ID2D1DeviceContext5* dc, const BoxShadow& s) {
    Baked layer = layerOf(s);
    dc->Flush();  // see dropShadow()
    blur->SetInput(0, layer.bmp.Get());
    blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, std::max(0.01f, s.blur / 2));
    return layer;
  };

  Baked result = bake(shape.w, shape.h, pad, [&](ID2D1DeviceContext5* dc) {
    // Outer shadows first, cut out of the box (CSS clips them to outside the border box).
    bool anyOuter = false;
    for (auto& s : list) {
      if (s.inset) continue;
      anyOuter = true;
      const Baked layer = blurLayer(dc, s);
      dc->DrawImage(blur.Get(), D2D1::Point2F(-pad, -pad));
    }
    if (anyOuter) {
      dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
      dc->FillGeometry(body.Get(), solid(kClear));
      dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    // Inset shadows, inside the box only.
    for (auto& s : list) {
      if (!s.inset) continue;
      const Baked layer = blurLayer(dc, s);
      dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), body.Get()), nullptr);
      dc->DrawImage(blur.Get(), D2D1::Point2F(-pad, -pad));
      dc->PopLayer();
    }
  });
  bakeCache_[k] = result;
  return result;
}

Baked Gfx::icon(const char* id, float size, D2D1_COLOR_F color, bool filled, bool shadow) {
  const std::string k = key("icon %s %.1f %d %d ", id, size, filled, shadow) + colorKey(color);
  auto it = bakeCache_.find(k);
  if (it != bakeCache_.end()) return it->second;
  const char* body = nullptr;
  for (auto& i : kIcons)
    if (!strcmp(i.id, id)) body = i.svg;
  if (!body) return {};
  const std::string c = hex(color);
  std::string svg = key(
      "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" "
      "fill=\"%s\" fill-opacity=\"%.3f\" stroke=\"%s\" stroke-opacity=\"%.3f\" stroke-width=\"2\" "
      "stroke-linecap=\"round\" stroke-linejoin=\"round\">",
      filled ? c.c_str() : "none", color.a, c.c_str(), color.a);
  svg += body;
  svg += "</svg>";

  ComPtr<IStream> stream = SHCreateMemStream(reinterpret_cast<const BYTE*>(svg.data()), (UINT)svg.size());
  ComPtr<ID2D1SvgDocument> doc;
  dc_->CreateSvgDocument(stream.Get(), D2D1::SizeF(size, size), &doc);
  if (!doc) return {};
  const float pad = roomFor(shadow);
  const Baked glyph = bake(size, size, pad, [&](ID2D1DeviceContext5* dc) { dc->DrawSvgDocument(doc.Get()); });
  const Baked result = shadow ? dropShadow(glyph, size, size, pad) : glyph;
  bakeCache_[k] = result;
  return result;
}

// drop-shadow(0 1px 2px rgb(0 0 0 / 55%)) under what `glyphs` holds, the white ink's soft shadow.
Baked Gfx::dropShadow(const Baked& glyphs, float w, float h, float pad) {
  ComPtr<ID2D1Effect> fx;
  dc_->CreateEffect(CLSID_D2D1Shadow, &fx);
  // Not yet flushed, the glyphs' bitmap could still hold what was in that memory: the effect took
  // another icon's shape for the shadow.
  dc_->Flush();
  fx->SetInput(0, glyphs.bmp.Get());
  fx->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, 1.f);
  fx->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, 0.55f));
  return bake(w, h, pad, [&](ID2D1DeviceContext5* dc) {
    dc->DrawImage(fx.Get(), D2D1::Point2F(-pad, -pad + 1));
    dc->DrawBitmap(glyphs.bmp.Get(), D2D1::RectF(-pad, -pad, -pad + glyphs.bw, -pad + glyphs.bh));
  });
}

ComPtr<IDWriteTextFormat> Gfx::format(float size, Weight weight) {
  auto k = std::make_pair(size, int(weight));
  auto it = formatCache_.find(k);
  if (it != formatCache_.end()) return it->second;
  ComPtr<IDWriteTextFormat3> f3;
  if (variable_) {
    // Segoe UI Variable with its optical size following the font size, as Chromium does.
    DWRITE_FONT_AXIS_VALUE axes[] = {{DWRITE_FONT_AXIS_TAG_WEIGHT, float(int(weight))},
                                     {DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, size}};
    dwrite_->CreateTextFormat(L"Segoe UI Variable", fonts_.Get(), axes, 2, size, L"es-AR", &f3);
  }
  ComPtr<IDWriteTextFormat> f;
  if (f3) {
    f = f3;
  } else {
    dwrite_->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT(int(weight)),
                              DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"es-AR", &f);
  }
  f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
  formatCache_[k] = f;
  return f;
}

ComPtr<IDWriteTextLayout> Gfx::layout(const std::wstring& s, float size, Weight weight,
                                      float maxWidth, bool tabular, DWRITE_TEXT_ALIGNMENT align,
                                      float lineHeight) {
  ComPtr<IDWriteTextLayout> l;
  dwrite_->CreateTextLayout(s.c_str(), (UINT32)s.size(), format(size, weight).Get(), maxWidth, kNoWrap,
                            &l);
  if (!l) return l;
  l->SetTextAlignment(align);
  if (maxWidth >= kNoWrap) l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  if (tabular) {
    ComPtr<IDWriteTypography> typo;
    dwrite_->CreateTypography(&typo);
    typo->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1});
    l->SetTypography(typo.Get(), {0, (UINT32)s.size()});
  }
  if (lineHeight > 0) {
    // CSS line-height: the line box is `lineHeight` tall with the text centered in it.
    ComPtr<IDWriteTextLayout3> l3;
    if (SUCCEEDED(l.As(&l3))) {
      DWRITE_LINE_SPACING sp{};
      sp.method = DWRITE_LINE_SPACING_METHOD_UNIFORM;
      sp.height = lineHeight;
      sp.baseline = lineHeight * 0.5f + size * 0.36f;
      sp.leadingBefore = 0;
      sp.fontLineGapUsage = DWRITE_FONT_LINE_GAP_USAGE_DISABLED;
      l3->SetLineSpacing(&sp);
    }
  }
  return l;
}

float Gfx::textWidth(const std::wstring& s, float size, Weight weight, bool tabular) {
  auto k = std::make_tuple(s, size, int(weight), tabular);
  if (auto it = widthCache_.find(k); it != widthCache_.end()) return it->second;
  auto l = layout(s, size, weight, kNoWrap, tabular);
  DWRITE_TEXT_METRICS m{};
  if (l) l->GetMetrics(&m);
  if (widthCache_.size() > kWidthsKept) widthCache_.clear();
  return widthCache_[k] = m.widthIncludingTrailingWhitespace;
}

Gfx::TextSize Gfx::measure(const std::wstring& s, float size, Weight weight, float maxWidth, float lineHeight) {
  auto k = std::make_tuple(s, size, int(weight), maxWidth, lineHeight);
  if (auto it = sizeCache_.find(k); it != sizeCache_.end()) return it->second;
  auto l = layout(s, size, weight, maxWidth, false, DWRITE_TEXT_ALIGNMENT_LEADING, lineHeight);
  DWRITE_TEXT_METRICS m{};
  if (l) l->GetMetrics(&m);
  if (sizeCache_.size() > kSizesKept) sizeCache_.clear();
  return sizeCache_[k] = {m.width, m.height, int(m.lineCount)};
}

// The texts come and go (each percentage of the zoom is one); the icons and shadows stay, or all of
// them would be made again in one frame.
void Gfx::dropText() {
  std::erase_if(bakeCache_, [](auto& b) { return b.first.starts_with("text ") || b.first.starts_with("label "); });
}

Baked Gfx::text(const std::wstring& s, float size, Weight weight, D2D1_COLOR_F color, bool shadow,
                bool tabular, float maxWidth, DWRITE_TEXT_ALIGNMENT align, float lineHeight) {
  const std::string k = key("text %.1f %d %d %d %.1f %d %.1f ", size, int(weight), shadow, tabular,
                            maxWidth, int(align), lineHeight) +
                        colorKey(color) + narrow(s);
  auto it = bakeCache_.find(k);
  if (it != bakeCache_.end()) return it->second;
  auto l = layout(s, size, weight, maxWidth > 0 ? maxWidth : kNoWrap, tabular, align, lineHeight);
  DWRITE_TEXT_METRICS m{};
  l->GetMetrics(&m);
  const float w = maxWidth > 0 ? maxWidth : std::ceil(m.widthIncludingTrailingWhitespace);
  const float h = std::ceil(m.height);
  const float pad = roomFor(shadow);
  const Baked glyphs = bake(w, h, pad, [&](ID2D1DeviceContext5* dc) {
    dc->DrawTextLayout(D2D1::Point2F(0, 0), l.Get(), solid(color), D2D1_DRAW_TEXT_OPTIONS_NONE);
  });
  // (text-shadow: 0 1px 2px rgb(0 0 0 / 55%))
  const Baked result = shadow ? dropShadow(glyphs, w, h, pad) : glyphs;
  if (bakeCache_.size() > kBakedBeforeText) dropText();
  bakeCache_[k] = result;
  return result;
}

Baked Gfx::label(const std::wstring& s, float size, Weight weight, D2D1_COLOR_F color, float maxWidth,
                 bool tabular) {
  const std::string k = key("label %.1f %d %d %.1f ", size, int(weight), tabular, maxWidth) + colorKey(color) +
                        narrow(s);
  auto it = bakeCache_.find(k);
  if (it != bakeCache_.end()) return it->second;
  auto l = layout(s, size, weight, kNoWrap, tabular);
  DWRITE_TEXT_METRICS m{};
  l->GetMetrics(&m);
  float w = std::ceil(m.widthIncludingTrailingWhitespace);
  if (maxWidth > 0 && w > maxWidth) {
    // text-overflow: ellipsis
    l->SetMaxWidth(maxWidth);
    l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> dots;
    dwrite_->CreateEllipsisTrimmingSign(l.Get(), &dots);
    l->SetTrimming(&trim, dots.Get());
    w = maxWidth;
  }
  const float h = std::ceil(m.height);
  Baked b = bake(w, h, 1, [&](ID2D1DeviceContext5* dc) {
    dc->DrawTextLayout(D2D1::Point2F(0, 0), l.Get(), solid(color), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  });
  if (bakeCache_.size() > kBakedBeforeLabel) dropText();
  bakeCache_[k] = b;
  return b;
}

Baked Gfx::caption(const std::wstring& s, const std::vector<DWRITE_TEXT_RANGE>& slanted, float size, float maxWidth) {
  std::string k = key("%.1f %.1f ", size, maxWidth) + narrow(s);
  for (auto& r : slanted) k += key(" %u %u", r.startPosition, r.length);
  if (caption_ && k == captionKey_) return caption_;
  auto l = layout(s, size, Weight::Semibold, maxWidth, false, DWRITE_TEXT_ALIGNMENT_CENTER, size * 1.25f);
  if (!l) return {};
  // Edge shows Segoe UI Variable at this size with the letters of a smaller one, a little wider.
  ComPtr<IDWriteTextLayout4> l4;
  if (variable_ && SUCCEEDED(l.As(&l4))) {
    const DWRITE_FONT_AXIS_VALUE axes[] = {{DWRITE_FONT_AXIS_TAG_WEIGHT, 600}, {DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, size * 0.75f}};
    l4->SetFontAxisValues(axes, 2, {0, UINT32(s.size())});
  }
  // Segoe UI has true italics; made from the variable one they lean too much onto what follows.
  for (auto& r : slanted) {
    l->SetFontCollection(nullptr, r);
    l->SetFontFamilyName(L"Segoe UI", r);
    l->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, r);
    l->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, r);
  }
  DWRITE_TEXT_METRICS m{};
  l->GetMetrics(&m);
  // Only as wide as its lines.
  const float w = std::ceil(m.width) + 2, h = std::ceil(m.height), pad = 12;
  const float left = std::floor(m.left) - 1;
  auto draw = [&](D2D1_COLOR_F color) {
    return bake(w, h, pad, [&](ID2D1DeviceContext5* dc) {
      dc->DrawTextLayout(D2D1::Point2F(-left, 0), l.Get(), solid(color), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    });
  };
  const Baked glyphs = draw(D2D1::ColorF(1, 1, 1, 1));
  // text-shadow: 0 0 3px #000, 0 0 3px #000, 0 2px 5px rgb(0 0 0 / 80%)
  auto shade = [&](float blur, float alpha) {
    ComPtr<ID2D1Effect> fx;
    dc_->CreateEffect(CLSID_D2D1Shadow, &fx);
    fx->SetInput(0, glyphs.bmp.Get());
    fx->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, blur / 2);
    fx->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, alpha));
    return fx;
  };
  dc_->Flush();  // see dropShadow()
  const auto tight = shade(3, 1), wide = shade(5, 0.8f);
  caption_ = bake(w, h, pad, [&](ID2D1DeviceContext5* dc) {
    dc->DrawImage(wide.Get(), D2D1::Point2F(-pad, -pad + 2));
    dc->DrawImage(tight.Get(), D2D1::Point2F(-pad, -pad));
    dc->DrawImage(tight.Get(), D2D1::Point2F(-pad, -pad));
    dc->DrawBitmap(glyphs.bmp.Get(), D2D1::RectF(-pad, -pad, -pad + glyphs.bw, -pad + glyphs.bh));
  });
  captionKey_ = k;
  return caption_;
}

ComPtr<ID2D1Bitmap1> Gfx::picture(const void* data, size_t size) {
  ComPtr<IWICImagingFactory> wic;
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> conv;
  ComPtr<ID2D1Bitmap1> bmp;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
      FAILED(wic->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(data)), DWORD(size))) ||
      FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
      FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom)))
    return bmp;
  const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, premultiplied(), 96, 96);
  dc_->CreateBitmapFromWicBitmap(conv.Get(), &props, &bmp);
  return bmp;
}

void Gfx::rectShadow(const RectF& r, float blur, D2D1_COLOR_F color, float opacity) {
  // A blurred square whose corners and edges are stretched around the rectangle.
  const float sigma = blur / 2;
  const float m = std::ceil(sigma * 3);  // reach of the blur on each side
  const float core = 2 * m + 4;          // the square, large enough that its middle is flat
  const std::string k = key("rect %.1f ", blur) + colorKey(color);
  Baked b;
  auto it = bakeCache_.find(k);
  if (it != bakeCache_.end()) {
    b = it->second;
  } else {
    ComPtr<ID2D1Effect> fx;
    dc_->CreateEffect(CLSID_D2D1GaussianBlur, &fx);
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, std::max(0.01f, sigma));
    Baked square = bake(core, core, m, [&](ID2D1DeviceContext5* dc) {
      dc->FillRectangle(D2D1::RectF(0, 0, core, core), solid(color));
    });
    dc_->Flush();  // see dropShadow()
    fx->SetInput(0, square.bmp.Get());
    b = bake(core, core, m, [&](ID2D1DeviceContext5* dc) { dc->DrawImage(fx.Get(), D2D1::Point2F(-m, -m)); });
    bakeCache_[k] = b;
  }
  // Nine slices: source in DIPs of the baked bitmap (size core + 2m), split at 2m and core.
  const float S = core + 2 * m;
  const float sx[4] = {0, 2 * m, 2 * m + 1, S};
  // The last slice is S - 2m - 1 = 2m + 3 wide in the source: the corner plus 3 flat pixels.
  const float tail = S - sx[2];
  const float dx[4] = {r.x - m, r.x + m, r.right() + m - tail, r.right() + m};
  const float dy[4] = {r.y - m, r.y + m, r.bottom() + m - tail, r.bottom() + m};
  if (r.w < 2 * m + 4 || r.h < 2 * m + 4) {
    // Too small to slice: stretch the whole square (the bitmap may be a fraction of a pixel larger).
    const D2D1_RECT_F src = D2D1::RectF(0, 0, S, S);
    dc_->DrawBitmap(b.bmp.Get(), D2D1::RectF(r.x - m, r.y - m, r.right() + m, r.bottom() + m), opacity,
                    D2D1_INTERPOLATION_MODE_LINEAR, &src);
    return;
  }
  for (int j = 0; j < 3; j++)
    for (int i = 0; i < 3; i++) {
      const D2D1_RECT_F dst = D2D1::RectF(dx[i], dy[j], dx[i + 1], dy[j + 1]);
      if (dst.right <= dst.left || dst.bottom <= dst.top) continue;
      const D2D1_RECT_F src = D2D1::RectF(sx[i], sx[j], sx[i + 1], sx[j + 1]);
      dc_->DrawBitmap(b.bmp.Get(), dst, opacity, D2D1_INTERPOLATION_MODE_LINEAR, &src);
    }
}

void Gfx::draw(const Baked& b, float x, float y, float opacity) {
  if (!b.bmp || opacity <= 0) return;
  dc_->DrawBitmap(b.bmp.Get(), D2D1::RectF(x - b.pad, y - b.pad, x - b.pad + b.bw, y - b.pad + b.bh),
                  opacity,
                  D2D1_INTERPOLATION_MODE_LINEAR);
}

float Gfx::onPixel(const Baked& b, float at) const {
  const float s = scale();
  return std::round((at - b.pad) * s) / s + b.pad;
}

void Gfx::clearCaches() {
  bakeCache_.clear();
  caption_ = {};
  formatCache_.clear();
  widthCache_.clear();
  sizeCache_.clear();
}
