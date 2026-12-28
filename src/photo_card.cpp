#include "photo_card.h"

namespace {

// What goes to the card at once, less for a photo read ahead of time: between one piece and the next
// the window's own frames get through.
constexpr UINT kPiece = 4u << 20, kPieceAhead = 1u << 20;  // bytes
constexpr UINT kBand = 256, kBandAhead = 64;               // rows of a smaller copy
// A still photo's smaller copies, each half the one before, go down to this longer side.
constexpr UINT kSmallestCopy = 1024;
// The graphics card's priority for a photo read ahead of time (the lowest there is).
constexpr int kAheadPriority = -7;
// How long the card may take over one piece before the photo is given up (ms).
constexpr DWORD kPieceTimeout = 5000;

// A millisecond, whatever Windows' clock ticks at (Sleep(1) may take sixteen).
void nap() {
  struct Timer {
    HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    ~Timer() {
      if (h) CloseHandle(h);
    }
  };
  thread_local Timer timer;
  LARGE_INTEGER due;
  due.QuadPart = -10000;  // a millisecond from now, in 100 ns
  if (timer.h && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer.h, 100);
  else Sleep(1);
}

}  // namespace

bool PhotoCard::ready() {
  if (device_ && device_->GetDeviceRemovedReason() == S_OK) return true;
  dc_.Reset();
  immediate_.Reset();
  device_.Reset();
  ComPtr<IDXGIFactory1> cards;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&cards)))) return false;
  ComPtr<IDXGIAdapter1> card, found;
  for (UINT i = 0; !found && cards->EnumAdapters1(i, &card) == S_OK; i++) {
    DXGI_ADAPTER_DESC1 d;
    card->GetDesc1(&d);
    if (d.AdapterLuid.LowPart == adapter_.LowPart && d.AdapterLuid.HighPart == adapter_.HighPart) found = card;
    card.Reset();
  }
  ComPtr<ID3D11Device> device;
  ComPtr<IDXGIDevice2> dxgi;
  ComPtr<ID2D1Factory1> factory;
  ComPtr<ID2D1Device> d2d;
  if (!found || FAILED(D3D11CreateDevice(found.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                         nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &immediate_)) ||
      FAILED(device.As(&dxgi)) ||
      FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(factory.GetAddressOf()))) ||
      FAILED(factory->CreateDevice(dxgi.Get(), &d2d)) ||
      FAILED(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_)))
    return false;
  device_ = device;
  dxgi_ = dxgi;
  made_++;
  priority_ = 0;
  if (!done_) done_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return true;
}

struct PhotoCard::Run {
  PhotoCard& card;
  const std::function<bool()>& ahead;
  const std::function<bool()>& stale;
  uint64_t device = 0;  // the one it began on
  bool slow = false;    // read ahead of time, as last asked
  bool urgent = false;  // counted among those the window waits for
  ~Run() {
    if (urgent) card.urgent_--;
  }
  // Before each piece. One read ahead of time leaves room for the window's frames, and waits while
  // a photo the window waits for is on its way. False to stop.
  bool next() {
    for (bool first = true;; first = false) {
      if (stale()) return false;
      slow = ahead();
      if (!slow) {
        if (!urgent) card.urgent_++;
        urgent = true;
        return true;
      }
      if (!first && card.urgent_ == 0) return true;
      nap();
    }
  }
};

// (With the lock.) False when the card was reset since the photo began: what it made is gone.
bool PhotoCard::turn(const Run& run) {
  if (made_ != run.device) return false;
  const int priority = run.slow ? kAheadPriority : 0;
  if (priority != priority_) dxgi_->SetGPUThreadPriority(priority);
  priority_ = priority;
  return true;
}

bool PhotoCard::make(const Run& run, UINT w, UINT h, CardLevel& out) {
  D3D11_TEXTURE2D_DESC d{};
  d.Width = w;
  d.Height = h;
  d.MipLevels = d.ArraySize = 1;
  d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  d.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
  ComPtr<IDXGIResource> resource;
  out.w = w;
  out.h = h;
  std::lock_guard lock(mutex_);
  return made_ == run.device && SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &out.texture)) &&
         SUCCEEDED(out.texture.As(&resource)) && SUCCEEDED(resource->GetSharedHandle(&out.handle));
}

// (With the lock.) Until the card has done what it was given.
bool PhotoCard::wait() {
  ResetEvent(done_);
  return SUCCEEDED(dxgi_->EnqueueSetEvent(done_)) && WaitForSingleObject(done_, kPieceTimeout) == WAIT_OBJECT_0 &&
         device_->GetDeviceRemovedReason() == S_OK;
}

bool PhotoCard::fill(Run& run, const CardLevel& level, const std::vector<uint8_t>& pixels) {
  const UINT stride = level.w * 4;
  for (UINT y = 0; y < level.h;) {
    if (!run.next()) return false;
    std::lock_guard lock(mutex_);
    if (!turn(run)) return false;
    const UINT rows = std::max(1u, (run.slow ? kPieceAhead : kPiece) / stride);
    const D3D11_BOX box{0, y, 0, level.w, std::min(level.h, y + rows), 1};
    immediate_->UpdateSubresource(level.texture.Get(), 0, &box, &pixels[size_t(y) * stride], stride, 0);
    if (!wait()) return false;
    y += rows;
  }
  return true;
}

// The next smaller copy, in high quality.
bool PhotoCard::halve(Run& run, const CardLevel& from, const CardLevel& to) {
  ComPtr<ID2D1Bitmap1> source, target;
  auto wrap = [&](const CardLevel& l, D2D1_BITMAP_OPTIONS options, ComPtr<ID2D1Bitmap1>& out) {
    ComPtr<IDXGISurface> surface;
    const auto props = D2D1::BitmapProperties1(
        options, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(l.texture.As(&surface)) && SUCCEEDED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), props, &out));
  };
  bool ok;
  {
    std::lock_guard lock(mutex_);
    ok = turn(run) && wrap(from, D2D1_BITMAP_OPTIONS_NONE, source) && wrap(to, D2D1_BITMAP_OPTIONS_TARGET, target);
  }
  for (UINT y = 0; ok && y < to.h;) {
    if (!run.next()) {
      ok = false;
      break;
    }
    std::lock_guard lock(mutex_);
    if (!turn(run)) {
      ok = false;
      break;
    }
    const UINT band = run.slow ? kBandAhead : kBand;
    dc_->SetTarget(target.Get());
    dc_->BeginDraw();
    dc_->PushAxisAlignedClip(D2D1::RectF(0, float(y), float(to.w), float(std::min(to.h, y + band))),
                             D2D1_ANTIALIAS_MODE_ALIASED);
    dc_->Clear(kClear);
    dc_->DrawBitmap(source.Get(), D2D1::RectF(0, 0, float(to.w), float(to.h)), 1,
                    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    dc_->PopAxisAlignedClip();
    ok = SUCCEEDED(dc_->EndDraw());
    dc_->SetTarget(nullptr);
    ok = ok && wait();
    y += band;
  }
  // (Direct2D's own, which the threads share, let go in turn too.)
  std::lock_guard lock(mutex_);
  source.Reset();
  target.Reset();
  return ok;
}

PhotoCard::~PhotoCard() {
  if (done_) CloseHandle(done_);
}

void PhotoCard::warm() {
  std::lock_guard lock(mutex_);
  ready();
}

bool PhotoCard::take(Decoded& d, const std::function<bool()>& ahead, const std::function<bool()>& stale) {
  Run run{*this, ahead, stale};
  {
    std::lock_guard lock(mutex_);
    if (!ready()) return false;
    run.device = made_;
  }
  std::vector<std::vector<CardLevel>> card;
  for (auto& pixels : d.frames) {
    auto& levels = card.emplace_back(1);
    if (!make(run, d.width, d.height, levels[0]) || !fill(run, levels[0], pixels)) return false;
    // Smaller copies of a still photo, so it stays smooth while it zooms and moves.
    if (d.frames.size() > 1 || d.preview || d.streamed) continue;
    for (UINT w = d.width, h = d.height; std::max(w, h) > kSmallestCopy;) {
      w = std::max<UINT>(1, w / 2);
      h = std::max<UINT>(1, h / 2);
      CardLevel next;
      if (!make(run, w, h, next) || !halve(run, levels.back(), next)) return false;
      levels.push_back(next);
    }
  }
  d.card = std::move(card);
  d.frames = {};
  return true;
}
