// The thread behind the player draws with mpv's OpenGL renderer straight into a Direct3D texture
// (WGL_NV_DX_interop, which NVIDIA, AMD and Intel offer), copies each finished frame into one of a
// few textures shared with the window's device, and tells the window. Where the two cannot share
// textures (a virtual machine, no graphics driver), mpv draws in memory instead and the window
// uploads each frame.
#include "player.h"

#include "anim.h"

#include "image.h"
#include "mpv.h"
#include "settings.h"
#include "thumbs.h"

#include <shlwapi.h>
#include <GL/gl.h>

#include <atomic>
#include <mutex>
#include <thread>

#pragma comment(lib, "opengl32.lib")

namespace {


constexpr int kSlots = 4;  // the last frame, the one the window draws, the one before it, and a free one
constexpr UINT kFirstW = 64, kFirstH = 36;  // the frames' size until the window says
constexpr uint32_t kOpaque = 0xFF000000;    // a pixel's alpha, whole

std::atomic<int> gCores{0};

bool turned(double rotation) { return std::abs(int(rotation)) % 180 == 90; }

}  // namespace

struct VideoCore {
  HWND hwnd = nullptr;
  LUID adapter{};
  bool hidden = false, software = false;
  HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::atomic<bool> quit{false}, told{false}, frameTold{false};
  std::atomic<mpv::Handle*> mpv{nullptr};  // null until it is ready
  bool watched = false;                    // the window follows mpv's properties (Player::watch)
  std::atomic<bool> failed{false};

  std::mutex mutex;
  // What the window asks for: the frames' size, and the number of the redraw it waits for.
  UINT wantW = kFirstW, wantH = kFirstH;
  uint64_t redraw = 0;
  // The frames: shared textures, or pixels.
  struct Slot {
    uint64_t id = 0;  // changes when the texture does
    ComPtr<ID3D11Texture2D> texture;
    HANDLE handle = nullptr;
    UINT w = 0, h = 0;
  } slots[kSlots];
  int last = -1, held = -1, before = -1;
  uint64_t serial = 0;  // counts frames
  uint64_t shown = 0;   // and the ones the window drew
  uint64_t drawn = 0;   // the redraw the last frame answers
  std::vector<uint32_t> pixels;
  UINT pw = 0, ph = 0;
  int turn = 0;  // the turn the file asks for, made here when drawing in memory
  // A frame asked for at the video's own size (grabW × grabH, turned back by grabTurn): it goes to the
  // window with WM_APP_SHOT.
  std::atomic<bool> grab{false};
  UINT grabW = 0, grabH = 0;
  int grabTurn = 0;

  ~VideoCore() { CloseHandle(wake); }
  void tell() {
    if (!told.exchange(true)) PostMessageW(hwnd, WM_APP_MPV, 0, 0);
  }
  void fail() {
    failed = true;
    tell();
  }
  void tellFrame() {
    if (!frameTold.exchange(true)) PostMessageW(hwnd, WM_APP_FRAME, 0, 0);
  }
};

namespace {

// ---------------------------------------------------------------------------------------------
// OpenGL on a hidden window of its own thread

typedef BOOL(WINAPI* DxSetShare)(void*, HANDLE);
typedef HANDLE(WINAPI* DxOpen)(void*);
typedef BOOL(WINAPI* DxClose)(HANDLE);
typedef HANDLE(WINAPI* DxRegister)(HANDLE, void*, GLuint, GLenum, GLenum);
typedef BOOL(WINAPI* DxUnregister)(HANDLE, HANDLE);
typedef BOOL(WINAPI* DxLock)(HANDLE, GLint, HANDLE*);
typedef void(APIENTRY* GenFramebuffers)(GLsizei, GLuint*);
typedef void(APIENTRY* BindFramebuffer)(GLenum, GLuint);
typedef void(APIENTRY* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum(APIENTRY* CheckFramebufferStatus)(GLenum);
typedef void(APIENTRY* DeleteFramebuffers)(GLsizei, const GLuint*);

constexpr GLenum kFramebuffer = 0x8D40, kColor0 = 0x8CE0, kComplete = 0x8CD5, kRgba8 = 0x8058;
constexpr GLenum kWriteDiscard = 0x0002;

void* glProc(void*, const char* name) {
  void* p = reinterpret_cast<void*>(wglGetProcAddress(name));
  const auto v = reinterpret_cast<intptr_t>(p);
  if (v >= -1 && v <= 3) {
    static HMODULE gl = GetModuleHandleW(L"opengl32.dll");
    p = reinterpret_cast<void*>(GetProcAddress(gl, name));
  }
  return p;
}

struct Gl {
  HWND window = nullptr;
  HDC dc = nullptr;
  HGLRC context = nullptr;
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> immediate;
  ComPtr<ID3D11Query> fence;
  HANDLE interop = nullptr;
  ComPtr<ID3D11Texture2D> texture;
  HANDLE object = nullptr;
  GLuint name = 0, fbo = 0;
  UINT w = 0, h = 0;

  DxOpen dxOpen = nullptr;
  DxClose dxClose = nullptr;
  DxRegister dxRegister = nullptr;
  DxUnregister dxUnregister = nullptr;
  DxLock dxLock = nullptr, dxUnlock = nullptr;
  GenFramebuffers genFramebuffers = nullptr;
  BindFramebuffer bindFramebuffer = nullptr;
  FramebufferTexture2D framebufferTexture2D = nullptr;
  CheckFramebufferStatus checkFramebufferStatus = nullptr;
  DeleteFramebuffers deleteFramebuffers = nullptr;

  bool start(LUID adapter) {
    if (Gfx::noCard) return false;
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"UMA.Chrono2.VideoGL";
    RegisterClassW(&wc);
    // Never shown: OpenGL only needs a window to be made from.
    window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                             nullptr, wc.hInstance, nullptr);
    dc = window ? GetDC(window) : nullptr;
    if (!dc) return false;
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) return false;
    context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return false;
    auto get = [](auto& f, const char* name) {
      f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(glProc(nullptr, name));
      return f != nullptr;
    };
    if (!get(dxOpen, "wglDXOpenDeviceNV") || !get(dxClose, "wglDXCloseDeviceNV") ||
        !get(dxRegister, "wglDXRegisterObjectNV") || !get(dxUnregister, "wglDXUnregisterObjectNV") ||
        !get(dxLock, "wglDXLockObjectsNV") || !get(dxUnlock, "wglDXUnlockObjectsNV") ||
        !get(genFramebuffers, "glGenFramebuffers") || !get(bindFramebuffer, "glBindFramebuffer") ||
        !get(framebufferTexture2D, "glFramebufferTexture2D") ||
        !get(checkFramebufferStatus, "glCheckFramebufferStatus") || !get(deleteFramebuffers, "glDeleteFramebuffers"))
      return false;
    // A device of this thread's own, on the card the window draws with.
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> card, found;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT i = 0; factory->EnumAdapters1(i, &card) == S_OK; i++) {
      DXGI_ADAPTER_DESC1 d;
      card->GetDesc1(&d);
      if (d.AdapterLuid.LowPart == adapter.LowPart && d.AdapterLuid.HighPart == adapter.HighPart) found = card;
      card.Reset();
    }
    if (!found || FAILED(D3D11CreateDevice(found.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                           nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &immediate)))
      return false;
    D3D11_QUERY_DESC q{D3D11_QUERY_EVENT, 0};
    device->CreateQuery(&q, &fence);
    interop = dxOpen(device.Get());
    return interop && fence && resize(kFirstW, kFirstH);
  }

  void drop() {
    if (object) dxUnregister(interop, object);
    object = nullptr;
    if (fbo) deleteFramebuffers(1, &fbo);
    if (name) glDeleteTextures(1, &name);
    fbo = name = 0;
    texture.Reset();
    w = h = 0;
  }

  bool resize(UINT nw, UINT nh) {
    if (nw == w && nh == h) return true;
    drop();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = nw;
    d.Height = nh;
    d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&d, nullptr, &texture))) return false;
    glGenTextures(1, &name);
    object = dxRegister(interop, texture.Get(), name, GL_TEXTURE_2D, kWriteDiscard);
    if (!object || !dxLock(interop, 1, &object)) return false;
    genFramebuffers(1, &fbo);
    bindFramebuffer(kFramebuffer, fbo);
    framebufferTexture2D(kFramebuffer, kColor0, GL_TEXTURE_2D, name, 0);
    const bool ok = checkFramebufferStatus(kFramebuffer) == kComplete;
    bindFramebuffer(kFramebuffer, 0);
    dxUnlock(interop, 1, &object);
    if (!ok) return false;
    w = nw;
    h = nh;
    return true;
  }

  // The texture at w × h, for mpv to draw into. False when it can't be had (the card was reset).
  bool lockFor(UINT nw, UINT nh) { return resize(nw, nh) && dxLock(interop, 1, &object); }

  // With the texture locked: mpv draws its frame into it, and lets it go. mpv's answer (negative,
  // nothing drawn).
  int render(mpv::RenderContext* mpvContext, int block) {
    mpv::GlFbo target{int(fbo), int(w), int(h), int(kRgba8)};
    mpv::RenderParam params[] = {{mpv::kRenderGlFbo, &target}, {mpv::kRenderBlockForTime, &block}, {mpv::kRenderEnd, nullptr}};
    const int done = mpv::api()->render_context_render(mpvContext, params);
    glFlush();
    dxUnlock(interop, 1, &object);
    return done;
  }

  void end() {
    if (context) {
      if (interop) {
        drop();
        dxClose(interop);
      }
      wglMakeCurrent(nullptr, nullptr);
      wglDeleteContext(context);
    }
    if (window) {
      if (dc) ReleaseDC(window, dc);
      DestroyWindow(window);
    }
    *this = {};
  }
};

constexpr double kCopyWait = 1;  // seconds the card may take to finish a copy

// Copies the frame just drawn into a free shared texture and, once the card has finished it, makes
// it the last one.
bool publish(VideoCore& core, Gl& gl, uint64_t redraw) {
  int at = -1;
  {
    std::lock_guard lock(core.mutex);
    for (int i = 0; i < kSlots; i++)
      if (i != core.last && i != core.held && i != core.before) at = i;
  }
  VideoCore::Slot& s = core.slots[at];
  if (s.w != gl.w || s.h != gl.h) {
    static std::atomic<uint64_t> ids{0};
    D3D11_TEXTURE2D_DESC d{};
    gl.texture->GetDesc(&d);
    d.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<IDXGIResource> resource;
    HANDLE handle = nullptr;
    if (FAILED(gl.device->CreateTexture2D(&d, nullptr, &texture)) || FAILED(texture.As(&resource)) ||
        FAILED(resource->GetSharedHandle(&handle)))
      return false;
    std::lock_guard lock(core.mutex);
    s.texture = texture;
    s.handle = handle;
    s.w = gl.w;
    s.h = gl.h;
    s.id = ++ids;
  }
  gl.immediate->CopyResource(s.texture.Get(), gl.texture.Get());
  gl.immediate->End(gl.fence.Get());
  gl.immediate->Flush();
  const double start = now();
  while (gl.immediate->GetData(gl.fence.Get(), nullptr, 0, 0) == S_FALSE) {
    if (now() - start > kCopyWait) return false;
    Sleep(0);
  }
  if (gl.device->GetDeviceRemovedReason() != S_OK) return false;
  std::lock_guard lock(core.mutex);
  core.last = at;
  core.serial++;
  core.drawn = redraw;
  return true;
}

// mpv's drawing in memory leaves out the turn a file asks for (a phone's video), which its drawing
// with OpenGL makes: it is drawn lying down and turned here. Gives back w × h pixels, packed.
bool drawInMemory(mpv::RenderContext* context, int turn, UINT w, UINT h, int block, std::vector<uint8_t>& raw,
                  std::vector<uint32_t>& out) {
  const UINT dw = turned(turn) ? h : w, dh = turned(turn) ? w : h;
  constexpr size_t kAlign = 64;  // mpv's rows start at multiples of it
  size_t stride = (size_t(dw) * 4 + kAlign - 1) & ~(kAlign - 1);
  raw.resize(stride * dh + kAlign);
  uint8_t* start = raw.data() + (kAlign - reinterpret_cast<uintptr_t>(raw.data()) % kAlign) % kAlign;
  int size[2] = {int(dw), int(dh)};
  mpv::RenderParam params[] = {{mpv::kRenderSwSize, size},         {mpv::kRenderSwFormat, (void*)"bgr0"},
                               {mpv::kRenderSwStride, &stride},    {mpv::kRenderSwPointer, start},
                               {mpv::kRenderBlockForTime, &block}, {mpv::kRenderEnd, nullptr}};
  if (mpv::api()->render_context_render(context, params) < 0) return false;
  out.resize(size_t(w) * h);
  for (UINT y = 0; y < dh; y++) {
    const uint32_t* row = reinterpret_cast<const uint32_t*>(start + y * stride);
    switch (turn) {
      case 90:
        for (UINT x = 0; x < dw; x++) out[size_t(x) * w + (w - 1 - y)] = row[x];
        break;
      case 180:
        for (UINT x = 0; x < dw; x++) out[size_t(h - 1 - y) * w + (w - 1 - x)] = row[x];
        break;
      case 270:
        for (UINT x = 0; x < dw; x++) out[size_t(h - 1 - x) * w + y] = row[x];
        break;
      default: memcpy(out.data() + size_t(y) * w, row, size_t(w) * 4);
    }
  }
  return true;
}

// The picture turned clockwise by `turn` (0, 90, 180 or 270), w × h once turned.
std::vector<uint32_t> turnedBy(const std::vector<uint32_t>& from, int turn, UINT w, UINT h) {
  if (!turn) return from;
  std::vector<uint32_t> out(from.size());
  for (UINT y = 0; y < h; y++)
    for (UINT x = 0; x < w; x++) {
      const size_t at = turn == 90    ? size_t(w - 1 - x) * h + y
                        : turn == 180 ? size_t(h - 1 - y) * w + (w - 1 - x)
                                      : size_t(x) * h + (h - 1 - y);
      out[size_t(y) * w + x] = from[at];
    }
  return out;
}

// mpv's frame drawn on the card at w × h, and read back.
bool readFromCard(Gl& gl, mpv::RenderContext* context, UINT w, UINT h, std::vector<uint32_t>& pixels) {
  if (!gl.lockFor(w, h)) return false;
  const int done = gl.render(context, 0);
  D3D11_TEXTURE2D_DESC d{};
  gl.texture->GetDesc(&d);
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> copy;
  D3D11_MAPPED_SUBRESOURCE map{};
  if (done < 0 || FAILED(gl.device->CreateTexture2D(&d, nullptr, &copy))) return false;
  gl.immediate->CopyResource(copy.Get(), gl.texture.Get());
  if (FAILED(gl.immediate->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
  pixels.resize(size_t(w) * h);
  for (UINT y = 0; y < h; y++)
    memcpy(&pixels[size_t(y) * w], static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, size_t(w) * 4);
  gl.immediate->Unmap(copy.Get(), 0);
  return true;
}

// The frame mpv has now, at the video's own size: what it draws on the card, read back.
bool readFrame(VideoCore& core, Gl& gl, mpv::RenderContext* context, Frame& out) {
  UINT w, h;
  int back;
  {
    std::lock_guard lock(core.mutex);
    w = core.grabW;
    h = core.grabH;
    back = (360 - core.grabTurn) % 360;
  }
  std::vector<uint32_t> pixels;
  if (core.software) {
    std::vector<uint8_t> raw;
    if (!drawInMemory(context, core.turn, w, h, 0, raw, pixels)) return false;
  } else if (!readFromCard(gl, context, w, h, pixels)) {
    return false;
  }
  if (back % 180) std::swap(w, h);
  pixels = turnedBy(pixels, back, w, h);
  for (auto& px : pixels) px |= kOpaque;
  out.width = w;
  out.height = h;
  out.bgra.resize(pixels.size() * 4);
  memcpy(out.bgra.data(), pixels.data(), out.bgra.size());
  return true;
}

// "software" in CHRONO2_VIDEO: the second way, for tests.
bool softwareForced() {
  wchar_t forced[16] = {};
  GetEnvironmentVariableW(L"CHRONO2_VIDEO", forced, 16);
  return !wcscmp(forced, L"software");
}

// The decoder for frames that come in memory: the graphics card's, if there is one.
const char* copyingDecoder() { return Gfx::noCard ? "no" : "auto-copy-safe"; }

mpv::Handle* openEngine(bool software, bool hidden) {
  return mpv::open({{"hwdec", software ? copyingDecoder() : "auto-safe"},
                    {"keep-open", "yes"},
                    {"volume-max", "200"},
                    {"audio-client-name", "Chrono"},
                    {"pause", "yes"},
                    // The hidden tests are silent.
                    {"ao", hidden ? "null" : "wasapi"}});
}

// mpv's renderer, with OpenGL or (`software`) in memory; null when it can't be made.
mpv::RenderContext* makeRenderer(mpv::Handle* h, bool software) {
  mpv::GlInit init{glProc, nullptr};
  mpv::RenderParam params[] = {{mpv::kRenderApiType, (void*)(software ? "sw" : "opengl")},
                               {software ? mpv::kRenderEnd : mpv::kRenderGlInit, &init},
                               {mpv::kRenderEnd, nullptr}};
  mpv::RenderContext* context = nullptr;
  return mpv::api()->render_context_create(&context, h, params) < 0 ? nullptr : context;
}

// mpv tells the core's thread of a frame to draw, and the window of the rest.
void listen(VideoCore& core, mpv::Handle* h, mpv::RenderContext* context) {
  const mpv::Api* a = mpv::api();
  a->render_context_set_update_callback(
      context, [](void* p) { SetEvent(static_cast<VideoCore*>(p)->wake); }, &core);
  a->set_wakeup_callback(h, [](void* p) { static_cast<VideoCore*>(p)->tell(); }, &core);
  // A redraw asked before the engine was ready is not missed.
  core.mpv = h;
  core.tell();
}

void letGo(mpv::Handle* h, mpv::RenderContext* context) {
  const mpv::Api* a = mpv::api();
  a->set_wakeup_callback(h, nullptr, nullptr);
  a->render_context_set_update_callback(context, nullptr, nullptr);
  a->render_context_free(context);
  a->terminate_destroy(h);
}

Player::FrameCounts countFrames(const VideoCore& core, mpv::Handle* h) {
  Player::FrameCounts counts{int64_t(core.serial), int64_t(core.shown)};
  mpv::api()->get_property(h, "frame-drop-count", mpv::kInt64, &counts.late);
  mpv::api()->get_property(h, "decoder-frame-drop-count", mpv::kInt64, &counts.undecoded);
  return counts;
}

void logFrameCounts(const Player::FrameCounts& counts) {
  logLine("video: %lld frames drawn, %lld shown, %lld dropped, %lld by the decoder", counts.drawn, counts.shown, counts.late,
          counts.undecoded);
}

// What the window asks for.
struct Wanted {
  UINT w, h;
  uint64_t redraw;
  int turn;
};

Wanted wantedOf(VideoCore& core) {
  std::lock_guard lock(core.mutex);
  return {core.wantW, core.wantH, core.redraw, core.turn};
}

// The frame asked for with Player::grabFrame goes to the window.
void sendGrabbed(VideoCore& core, Gl& gl, mpv::RenderContext* context) {
  auto* frame = new Frame;
  if (!readFrame(core, gl, context, *frame)) frame->bgra.clear();
  if (!PostMessageW(core.hwnd, WM_APP_SHOT, 0, LPARAM(frame))) delete frame;
}

// The core's thread while mpv runs: a frame each time mpv has a new one or the window asks for
// another, until the window lets go or the card does.
class FrameLoop {
 public:
  FrameLoop(VideoCore& core, Gl& gl, mpv::RenderContext* context) : core_(core), gl_(gl), context_(context) {}

  void run() {
    while (WaitForSingleObject(core_.wake, INFINITE) == WAIT_OBJECT_0 && !core_.quit) {
      const bool fresh = (mpv::api()->render_context_update(context_) & mpv::kUpdateFrame) != 0;
      const Wanted want = wantedOf(core_);
      if (!fresh && want.w == drawnW_ && want.h == drawnH_ && want.redraw == answered_) {
        if (core_.grab.exchange(false)) sendGrabbed(core_, gl_, context_);
        continue;
      }
      const int block = fresh ? 1 : 0;
      const Drew drew = core_.software ? drawInMemoryNow(want, block) : drawOnCard(want, block);
      if (drew == Drew::Lost) break;
      if (drew == Drew::Nothing) continue;
      drawnW_ = want.w;
      drawnH_ = want.h;
      answered_ = want.redraw;
      core_.tellFrame();
      if (core_.grab) SetEvent(core_.wake);
    }
  }

 private:
  enum class Drew { Frame, Nothing, Lost };

  Drew drawInMemoryNow(const Wanted& want, int block) {
    if (!drawInMemory(context_, want.turn, want.w, want.h, block, raw_, made_)) return Drew::Nothing;
    std::lock_guard lock(core_.mutex);
    core_.pixels.swap(made_);
    core_.pw = want.w;
    core_.ph = want.h;
    core_.serial++;
    core_.drawn = want.redraw;
    return Drew::Frame;
  }

  Drew drawOnCard(const Wanted& want, int block) {
    if (!gl_.lockFor(want.w, want.h)) {
      // The card was reset: the window, which loses its device too, starts everything again.
      logLine("video: the card let go");
      core_.fail();
      return Drew::Lost;
    }
    if (gl_.render(context_, block) < 0) return Drew::Nothing;
    if (!publish(core_, gl_, want.redraw)) {
      logLine("video: the frame could not be shared");
      core_.fail();
      return Drew::Lost;
    }
    return Drew::Frame;
  }

  VideoCore& core_;
  Gl& gl_;
  mpv::RenderContext* context_;
  std::vector<uint8_t> raw_;
  std::vector<uint32_t> made_;
  UINT drawnW_ = 0, drawnH_ = 0;  // the size of the last frame drawn
  uint64_t answered_ = 0;         // and the redraw it answered
};

void runCore(std::shared_ptr<VideoCore> core) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const mpv::Api* a = mpv::api();
  Gl gl;
  bool software = softwareForced() || !a || !gl.start(core->adapter);
  mpv::Handle* h = a ? openEngine(software, core->hidden) : nullptr;
  mpv::RenderContext* context = h ? makeRenderer(h, software) : nullptr;
  if (h && !context && !software) {
    software = true;
    context = makeRenderer(h, software);
  }
  if (context) {
    core->software = software;
    logLine("video: %s", software ? "software" : "opengl + d3d11");
    listen(*core, h, context);
    FrameLoop(*core, gl, context).run();
    logFrameCounts(countFrames(*core, h));
    while (!core->quit) WaitForSingleObject(core->wake, INFINITE);  // it failed: until the window lets go
    letGo(h, context);
    for (auto& s : core->slots) s = {};
    gl.end();
  } else {
    if (h) a->terminate_destroy(h);
    gl.end();
    core->fail();
  }
  gCores--;
  CoUninitialize();
}

// Replies carry the load they belong to, what was asked and, for a subtitle file, which one.
enum Asked { kAskNothing, kAskLoad, kAskTracks, kAskChapters, kAskDuration, kAskParams, kAskSubtitle, kAskHide };
constexpr int kLoadShift = 24, kWhichShift = 4;
constexpr uint64_t kAskedBits = 15, kWhichBits = 0xFFFFF;
uint64_t reply(uint64_t load, Asked what, uint64_t which = 0) { return load << kLoadShift | which << kWhichShift | what; }
uint64_t loadOf(uint64_t reply) { return reply >> kLoadShift; }
Asked askedOf(uint64_t reply) { return Asked(reply & kAskedBits); }
size_t whichOf(uint64_t reply) { return size_t(reply >> kWhichShift & kWhichBits); }

// While a seek goes, mpv's times wait this long (seconds) for it to get there.
constexpr double kSeekPatience = 2;
// A video that is at its start with no picture is asked for it again, every so often, this long.
constexpr double kPicturePatience = 2;
constexpr UINT kPictureRetryMs = 100;
constexpr double kEndMargin = 0.05;  // a seek goes at most this close to the end
// A video to start this close to its end, or past it, starts from the beginning.
constexpr double kTooLate = 1;
// Once mpv says its picture has turned, its frames are awaited this long more (seconds).
constexpr double kTurnSettles = 0.06;
constexpr double kUnmutedVolume = 0.5;  // unmuting a video set to nothing

std::vector<VideoTrack> readTracks(const mpv::Node& node) {
  std::vector<VideoTrack> tracks;
  if (node.format != mpv::kArray || !node.u.list) return tracks;
  for (int i = 0; i < node.u.list->num; i++) {
    const mpv::Node& n = node.u.list->values[i];
    VideoTrack t;
    t.id = int64_t(mpv::number(n, "id"));
    t.type = mpv::text(n, "type");
    t.codec = mpv::text(n, "codec");
    t.profile = mpv::text(n, "codec-profile");
    t.lang = mpv::text(n, "lang");
    t.title = mpv::text(n, "title");
    t.def = mpv::flag(n, "default");
    t.forced = mpv::flag(n, "forced");
    t.albumart = mpv::flag(n, "albumart");
    t.fps = mpv::number(n, "demux-fps");
    t.channels = int(mpv::number(n, "demux-channel-count"));
    tracks.push_back(t);
  }
  return tracks;
}

bool hasVideo(const std::vector<VideoTrack>& tracks) {
  // Cover art inside a music file is a picture, not the video.
  return std::any_of(tracks.begin(), tracks.end(), [](auto& t) { return t.type == L"video" && !t.albumart; });
}

// Subtitles that are only text: the viewer draws them. Styled ones (ASS, SSA) and pictures
// (Blu-ray, DVD) are mpv's, with their own fonts and places.
bool plainText(const std::wstring& codec) {
  for (auto c : {L"subrip", L"srt", L"webvtt", L"webvtt-webm", L"mov_text", L"text", L"microdvd", L"subviewer", L"subviewer1",
                 L"sami", L"realtext", L"mpl2", L"pjs", L"vplayer", L"stl"})
    if (codec == c) return true;
  return false;
}

// The subtitle files beside a video whose name begins with its name ("Película.srt",
// "Película.es.srt"): the one with just its name first, as it is the one shown by itself.
std::vector<std::wstring> subtitlesBeside(const std::wstring& video) {
  std::vector<std::wstring> found;
  const size_t slash = video.find_last_of(L'\\');
  if (slash == std::wstring::npos) return found;
  const std::wstring folder = video.substr(0, slash + 1), name = video.substr(slash + 1);
  const std::wstring stem = name.substr(0, name.find_last_of(L'.'));
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileExW((longPath(folder) + stem + L".*").c_str(), FindExInfoBasic, &d, FindExSearchNameMatch, nullptr, 0);
  if (h == INVALID_HANDLE_VALUE) return found;
  do {
    const std::wstring ext = extensionOf(d.cFileName);
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    if (ext == L"srt" || ext == L"ass" || ext == L"ssa" || ext == L"vtt") found.push_back(folder + d.cFileName);
  } while (FindNextFileW(h, &d));
  FindClose(h);
  std::sort(found.begin(), found.end(), [&](auto& a, auto& b) {
    const size_t own = folder.size() + stem.size() + 4;  // the name and ".srt"
    if ((a.size() == own) != (b.size() == own)) return a.size() == own;
    return StrCmpLogicalW(a.c_str(), b.c_str()) < 0;
  });
  return found;
}

// The picture's size as it shows: its pixels' shape and the turn the file asks for included.
void shownSize(const mpv::Node& params, UINT& w, UINT& h) {
  double dw = mpv::number(params, "dw"), dh = mpv::number(params, "dh");
  if (turned(mpv::number(params, "rotate"))) std::swap(dw, dh);
  w = UINT(std::lround(dw));
  h = UINT(std::lround(dh));
}

int turnOf(const mpv::Node& params) { return (int(mpv::number(params, "rotate")) % 360 + 360) % 360; }

// A side in whole pixels, one at least.
UINT pixelSide(double side) { return std::max(1u, UINT(std::lround(side))); }

// Within a box, keeping its shape; never larger than it is.
void within(UINT boxW, UINT boxH, UINT& w, UINT& h) {
  const double k = std::min({1.0, double(boxW) / w, double(boxH) / h});
  w = pixelSide(w * k);
  h = pixelSide(h * k);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The player

Player::~Player() { close(); }

Player::FrameCounts Player::frameCounts() const {
  mpv::Handle* h = core_ ? core_->mpv.load() : nullptr;
  return h ? countFrames(*core_, h) : FrameCounts{};
}

void Player::startCore(Gfx& gfx) {
  core_ = std::make_shared<VideoCore>();
  core_->hwnd = hwnd_;
  core_->adapter = gfx.adapter();
  core_->hidden = hidden_;
  gCores++;
  std::thread(runCore, core_).detach();
}

void Player::close() {
  if (awakeHeld_) SetThreadExecutionState(ES_CONTINUOUS);
  awakeHeld_ = false;
  path_.clear();
  ready_ = opened_ = false;
  playing = false;
  bitmaps_.clear();
  current_.Reset();
  software_.Reset();
  if (core_) letCoreGo();
}

void Player::letCoreGo() {
  core_->quit = true;
  SetEvent(core_->wake);
  core_.reset();
}

void Player::waitAll() {
  constexpr int kChecks = 200;
  constexpr DWORD kCheckEvery = 10;  // ms: two seconds in all
  for (int i = 0; i < kChecks && gCores > 0; i++) Sleep(kCheckEvery);
}

void Player::load(HWND hwnd, Gfx& gfx, const std::wstring& path, double at, bool hidden) {
  hwnd_ = hwnd;
  hidden_ = hidden;
  if (!soundRead_ && !silent) readSound();
  path_ = path;
  load_++;
  opened_ = restarted_ = ready_ = false;
  width = height = 0;
  start_ = time = at;
  const double keptRate = rate;
  if (!kept_) {
    subtitle = {};
    subtitleFiles.clear();
    audioId_ = 0;
  }
  duration = pictureDue_ = 0;
  playing = ended = false;
  paused_ = true;
  rate = kept_ ? keptRate : 1;
  seeking_ = 0;
  waitingSince = 0;
  tracks.clear();
  chapters.clear();
  cue.clear();
  inPicture_ = turning_ = false;
  turn_ = nextTurn_ = frameTurn_ = 0;
  tracksKnown_ = false;
  filesKnown_ = chosen_ = kept_ || silent;
  if (!kept_ && !silent) findSubtitleFiles();
  again_ = kept_;
  kept_ = false;
  // An engine that failed is replaced.
  if (core_ && core_->failed) letCoreGo();
  if (!core_) startCore(gfx);
  else if (core_->mpv) openFile();
}

void Player::readSound() {
  const Sound s = loadSound();
  boost = s.boost;
  volume = std::min(maxVolume(), s.volume);
  muted = s.muted;
  soundRead_ = true;
}

// Looked up apart, as on a slow drive that takes its time: they come with WM_APP_SUBS.
void Player::findSubtitleFiles() {
  std::thread([hwnd = hwnd_, path = path_, load = load_] {
    auto* files = new std::vector<std::wstring>(subtitlesBeside(path));
    if (!PostMessageW(hwnd, WM_APP_SUBS, WPARAM(load), LPARAM(files))) delete files;
  }).detach();
}

void Player::stop() {
  if (path_.empty()) return;
  path_.clear();
  load_++;
  ready_ = opened_ = false;
  playing = ended = false;
  time = duration = waitingSince = 0;
  hold();
  current_.Reset();
  command({"stop"});
}

void Player::openFile() {
  opened_ = true;
  if (!core_->watched) watch();
  set("pause", true);
  set("speed", rate);
  set("sub-pos", double(place_));
  set("video-rotate", "0");
  set("loop-file", loop ? "inf" : "no");
  sendVolume();
  std::string path = narrow(longPath(plainPath(path_)));
  // Always with `aid`: mpv would keep the last video's track.
  const std::string aid = silent ? "no" : audioId_ ? std::to_string(audioId_) : "auto";
  char options[96];
  snprintf(options, sizeof options, "sid=no,start=%.3f,aid=%s", start_, aid.c_str());
  const char* args[] = {"loadfile", path.c_str(), "replace", "-1", options, nullptr};
  mpv::api()->command_async(core_->mpv, reply(load_, kAskLoad), args);
}

void Player::command(std::initializer_list<const char*> args) {
  if (!core_ || !core_->mpv) return;
  std::vector<const char*> list(args);
  list.push_back(nullptr);
  mpv::api()->command_async(core_->mpv, 0, list.data());
}

void Player::property(const char* name, int format, void* data) {
  if (core_ && core_->mpv) mpv::api()->set_property_async(core_->mpv, 0, name, format, data);
}
void Player::set(const char* name, double value) { property(name, mpv::kDouble, &value); }
void Player::set(const char* name, bool value) {
  int flag = value;
  property(name, mpv::kFlag, &flag);
}
void Player::set(const char* name, const char* value) { property(name, mpv::kString, &value); }

void Player::sendVolume() {
  set("volume", volume * 100);
  set("mute", muted);
}

void Player::drain() {
  if (!core_) return;
  core_->told = false;
  if (core_->failed) {
    if (!path_.empty() && onFailed) {
      const bool missing = !mpv::api();
      if (ready_ && onLost) {
        onLost();
        return;
      }
      fail(missing ? say::noEngine() : say::engineFailed());
    }
    return;
  }
  mpv::Handle* h = core_->mpv;
  if (!h) return;
  if (!path_.empty() && !opened_) openFile();
  bool changed = false;
  for (;;) {
    const mpv::Event* e = mpv::api()->wait_event(h, 0);
    if (!e->id) break;
    const Heard heard = hear(*e);
    if (heard == Heard::Gone) {
      // The events left are for another turn: mpv says nothing of the next ones until it has been
      // asked for all of these.
      if (core_) core_->tell();
      return;
    }
    if (heard == Heard::Changed) changed = true;
  }
  if (changed && onChange) onChange();
}

void Player::fail(const wchar_t* reason) {
  path_.clear();
  load_++;
  ready_ = false;
  playing = false;
  hold();
  if (onFailed) onFailed(reason);
}

void Player::watch() {
  core_->watched = true;
  static const std::pair<const char*, int> watched[] = {
      {"time-pos", mpv::kDouble},      {"duration", mpv::kDouble}, {"pause", mpv::kFlag},
      {"eof-reached", mpv::kFlag},     {"seeking", mpv::kFlag},    {"paused-for-cache", mpv::kFlag},
      {"aid", mpv::kInt64},            {"sub-text/ass", mpv::kString},
      {"video-out-params/rotate", mpv::kInt64}};
  for (auto& [name, format] : watched) mpv::api()->observe_property(core_->mpv, 0, name, format);
}

bool Player::mine(const mpv::Event& e) const { return loadOf(e.reply) == load_; }

Player::Heard Player::hear(const mpv::Event& e) {
  switch (e.id) {
    case mpv::kCommandReply: return commandDone(e);
    case mpv::kSetPropertyReply:
      if (mine(e) && askedOf(e.reply) == kAskHide) askFrame();
      return Heard::Nothing;
    case mpv::kEndFile: return fileEnded(e);
    case mpv::kFileLoaded:
      fileLoaded();
      return Heard::Nothing;
    case mpv::kPlaybackRestart:
      playbackRestarted();
      return Heard::Changed;
    case mpv::kGetPropertyReply: return propertyRead(e);
    case mpv::kPropertyChange: return propertyChanged(*static_cast<mpv::EventProperty*>(e.data));
  }
  return Heard::Nothing;
}

Player::Heard Player::commandDone(const mpv::Event& e) {
  if (!mine(e)) return Heard::Nothing;
  // From here on, what comes is this file's.
  if (askedOf(e.reply) == kAskLoad) loading_ = load_;
  if (askedOf(e.reply) != kAskSubtitle) return Heard::Nothing;
  const size_t which = whichOf(e.reply);
  const bool still = which < subtitleFiles.size() && subtitle.file == subtitleFiles[which];
  if (e.error < 0 && still) {
    subtitle = {};
    applySubtitle();
    if (onProblem) onProblem(say::cannotReadSubtitles());
    return Heard::Changed;
  }
  if (e.error >= 0 && !still) applySubtitle();  // another one was picked while this one was read, which put it on
  return Heard::Nothing;
}

Player::Heard Player::fileEnded(const mpv::Event& e) {
  if (loading_ != load_ || static_cast<mpv::EventEndFile*>(e.data)->reason != mpv::kEndedByError || path_.empty())
    return Heard::Nothing;
  fail(say::brokenVideo());
  return Heard::Gone;
}

void Player::fileLoaded() {
  if (loading_ != load_ || path_.empty()) return;
  const mpv::Api* a = mpv::api();
  a->get_property_async(core_->mpv, reply(load_, kAskTracks), "track-list", mpv::kNode);
  a->get_property_async(core_->mpv, reply(load_, kAskChapters), "chapter-list", mpv::kNode);
  a->get_property_async(core_->mpv, reply(load_, kAskDuration), "duration", mpv::kDouble);
}

void Player::playbackRestarted() {
  seeking_ = 0;
  askPicture();
}

void Player::askPicture() {
  if (loading_ == load_ && !path_.empty() && !restarted_)
    mpv::api()->get_property_async(core_->mpv, reply(load_, kAskParams), "video-params", mpv::kNode);
}

// mpv is at the start with no picture: the file is damaged, though its sound may be fine, or the picture
// is late.
Player::Heard Player::pictureMissing() {
  if (!pictureDue_) pictureDue_ = now() + kPicturePatience;
  if (now() < pictureDue_ || waitingSince) {
    SetTimer(hwnd_, UINT_PTR(this), kPictureRetryMs, [](HWND hwnd, UINT, UINT_PTR id, DWORD) {
      KillTimer(hwnd, id);
      auto* player = reinterpret_cast<Player*>(id);
      if (player->pictureDue_) player->askPicture();
    });
    return Heard::Nothing;
  }
  command({"stop"});
  fail(say::brokenVideo());
  return Heard::Gone;
}

Player::Heard Player::propertyRead(const mpv::Event& e) {
  if (!mine(e)) return Heard::Nothing;
  if (e.error < 0) return askedOf(e.reply) == kAskParams ? pictureMissing() : Heard::Nothing;
  auto* p = static_cast<mpv::EventProperty*>(e.data);
  if (p->format == mpv::kDouble) {
    durationRead(*static_cast<double*>(p->data));
  } else if (p->format == mpv::kNode) {
    const mpv::Node& node = *static_cast<mpv::Node*>(p->data);
    switch (askedOf(e.reply)) {
      case kAskTracks:
        if (!tracksRead(node)) return Heard::Gone;
        break;
      case kAskChapters: chaptersRead(node); break;
      case kAskParams:
        if (!videoParamsRead(node)) return pictureMissing();
        break;
      default: break;
    }
  }
  return Heard::Changed;
}

void Player::durationRead(double seconds) {
  duration = seconds;
  // Left further than it lasts now (another file took its name): from the start.
  if (!ready_ && duration > 0 && start_ > duration - kTooLate) {
    start_ = time = 0;
    command({"seek", "0", "absolute"});
  }
}

bool Player::tracksRead(const mpv::Node& list) {
  tracks = readTracks(list);
  if (!hasVideo(tracks)) {
    stop();
    if (onFailed) onFailed(say::noVideoInFile());
    return false;
  }
  tracksKnown_ = true;
  if (chosen_) applySubtitle();
  else chooseSubtitle();
  return true;
}

void Player::chaptersRead(const mpv::Node& list) {
  if (list.format == mpv::kArray && list.u.list)
    for (int i = 0; i < list.u.list->num; i++)
      chapters.push_back({mpv::text(list.u.list->values[i], "title"), mpv::number(list.u.list->values[i], "time")});
}

bool Player::videoParamsRead(const mpv::Node& params) {
  if (restarted_) return true;
  shownSize(params, width, height);
  if (!width || !height) return false;
  pictureDue_ = 0;
  // Its first frame, as large as the window may show it, is asked for again: only once that one
  // comes is the video there (a frame before it may be another's).
  RECT r;
  GetClientRect(hwnd_, &r);
  UINT w = width, h = height;
  within(std::max(1l, r.right), std::max(1l, r.bottom), w, h);
  restarted_ = true;
  std::lock_guard lock(core_->mutex);
  core_->turn = turnOf(params);
  core_->wantW = w;
  core_->wantH = h;
  awaited_ = ++core_->redraw;
  SetEvent(core_->wake);
  return true;
}

Player::Heard Player::propertyChanged(const mpv::EventProperty& p) {
  const std::string name = p.name;
  if (p.format == mpv::kDouble) return numberChanged(name, *static_cast<double*>(p.data));
  if (p.format == mpv::kFlag) return flagChanged(name, *static_cast<int*>(p.data) != 0);
  if (p.format == mpv::kInt64 && name == "aid") {
    audioId_ = *static_cast<int64_t*>(p.data);
    return Heard::Changed;
  }
  if (p.format == mpv::kInt64 && name == "video-out-params/rotate") {
    if (turning_ && *static_cast<int64_t*>(p.data) == (core_->turn + turn_) % 360) {
      turnedAt_ = now();
      return Heard::Changed;
    }
    return Heard::Nothing;
  }
  if (name == "sub-text/ass") {
    cue = p.format == mpv::kString && !inPicture_ && !subtitle.none() ? widen(*static_cast<char**>(p.data)) : L"";
    return Heard::Changed;
  }
  return Heard::Nothing;
}

Player::Heard Player::numberChanged(const std::string& name, double value) {
  if (name == "time-pos") {
    lastTime_ = value;
    // While it goes somewhere the bar stays there, not at the times on the way.
    if (!ended && (!seeking_ || now() - seeking_ > kSeekPatience)) {
      time = value;
      return Heard::Changed;
    }
    return Heard::Nothing;
  }
  if (name == "duration" && value > 0) {
    duration = value;
    return Heard::Changed;
  }
  return Heard::Nothing;
}

Player::Heard Player::flagChanged(const std::string& name, bool value) {
  if (name == "pause") {
    paused_ = value;
  } else if (name == "eof-reached") {
    if (value && !ended && ready_) return reachedEnd();
    if (!value && ended) {  // a frame back from its end
      ended = false;
      time = lastTime_;
    }
  } else {  // seeking, or waiting for the file
    waitingSince = value ? (waitingSince ? waitingSince : now()) : 0;
  }
  playing = ready_ && !paused_ && !ended;
  hold();
  return Heard::Changed;
}

Player::Heard Player::reachedEnd() {
  ended = true;
  playing = false;
  time = duration;  // (mpv stays at the last frame's own time)
  hold();
  if (onChange) onChange();
  if (onEnded) onEnded();
  // Gone when it moved on to another video.
  return path_.empty() || !ready_ ? Heard::Gone : Heard::Nothing;
}

void Player::hold() {
  if (playing == awakeHeld_ || hidden_ || silent) return;
  awakeHeld_ = playing;
  SetThreadExecutionState(playing ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
}

const VideoTrack* Player::video() const {
  for (auto& t : tracks)
    if (t.type == L"video" && !t.albumart) return &t;
  return nullptr;
}

const VideoTrack* Player::audio() const {
  for (auto& t : tracks)
    if (t.type == L"audio" && t.id == audioId_) return &t;
  return nullptr;
}

// ---------------------------------------------------------------------------------------------
// What the controls do (they show at once; mpv follows)

void Player::play() {
  if (!ready_) return;
  if (ended) seek(0);
  ended = false;
  paused_ = false;
  playing = true;
  set("pause", false);
  hold();
  if (onChange) onChange();
}

void Player::pause() {
  if (!ready_) return;
  paused_ = true;
  playing = false;
  set("pause", true);
  hold();
  if (onChange) onChange();
}

void Player::toggle() {
  if (playing) pause();
  else play();
}

void Player::rewind() {
  pause();
  seek(0);
}

void Player::seek(double to) {
  const bool toEnd = duration > kEndMargin && to >= duration - kEndMargin;
  if (!ready_ || (ended && toEnd)) return;  // (it is there already)
  time = std::max(0.0, duration > 0 ? std::min(to, duration - kEndMargin) : to);
  ended = false;
  seeking_ = now();
  char at[32];
  snprintf(at, sizeof at, "%.3f", time);
  command({"seek", at, "absolute"});
  if (onChange) onChange();
}

void Player::frameStep(int direction) {
  // At its end there is no next frame; going back, it is no longer ended once mpv says so.
  if (!ready_ || (ended && direction > 0)) return;
  command({direction > 0 ? "frame-step" : "frame-back-step"});
}

void Player::setRate(double value) {
  rate = value;
  set("speed", value);
  if (onChange) onChange();
}

void Player::setVolume(double value) {
  volume = std::min(maxVolume(), std::max(0.0, std::round(value * 100) / 100));
  muted = volume == 0;
  sendVolume();
  saveSound();
}

void Player::toggleMute() {
  muted = !muted;
  if (!muted && volume == 0) volume = kUnmutedVolume;
  sendVolume();
  saveSound();
}

void Player::setBoost(bool on) {
  boost = on;
  if (!on && volume > 1) volume = 1;
  set("volume", volume * 100);
  saveSound();
}

void Player::setAudio(int64_t track) {
  audioId_ = track;
  set("aid", std::to_string(track).c_str());  // (mpv takes no double for it)
  if (onChange) onChange();
}

std::vector<const VideoTrack*> Player::tracksOf(const wchar_t* type) const {
  std::vector<const VideoTrack*> list;
  for (auto& t : tracks)
    if (t.type == type) list.push_back(&t);
  return list;
}

void Player::beside(WPARAM load, std::vector<std::wstring>* raw) {
  std::unique_ptr<std::vector<std::wstring>> files(raw);
  if (load != WPARAM(load_) || filesKnown_) return;
  subtitleFiles.insert(subtitleFiles.begin(), files->begin(), files->end());
  filesKnown_ = true;
  chooseSubtitle();
  if (onChange) onChange();
}

void Player::chooseSubtitle() {
  // Like other players: the file's own default or forced subtitle, else a file beside it.
  if (chosen_ || !tracksKnown_ || !filesKnown_ || path_.empty()) return;
  chosen_ = true;
  for (auto* t : tracksOf(L"sub"))
    if (t->def || t->forced) {
      setSubtitle({t->id, L""});
      return;
    }
  if (!subtitleFiles.empty()) setSubtitle({0, subtitleFiles[0]});
}

void Player::setSubtitle(Subtitle s) {
  chosen_ = true;
  subtitle = std::move(s);
  applySubtitle();
  if (onChange) onChange();
}

void Player::addSubtitle(const std::wstring& file) {
  auto at = std::find_if(subtitleFiles.begin(), subtitleFiles.end(), [&](auto& f) { return samePath(f, file); });
  if (at == subtitleFiles.end()) at = subtitleFiles.insert(at, file);
  setSubtitle({0, *at});
}

void Player::applySubtitle() {
  if (!core_ || !core_->mpv) return;
  cue.clear();
  set("sid", "no");
  if (subtitle.none()) return;
  if (subtitle.track) {
    for (auto& t : tracks)
      if (t.type == L"sub" && t.id == subtitle.track) inPicture_ = !plainText(t.codec);
    set("sub-visibility", inPicture_);
    set("sid", std::to_string(subtitle.track).c_str());
    return;
  }
  const std::wstring ext = extensionOf(subtitle.file);
  inPicture_ = ext == L"ass" || ext == L"ssa";
  set("sub-visibility", inPicture_);
  const size_t which = std::find(subtitleFiles.begin(), subtitleFiles.end(), subtitle.file) - subtitleFiles.begin();
  const std::string file = narrow(longPath(plainPath(subtitle.file)));
  // "cached": one already loaded is put on again.
  const char* args[] = {"sub-add", file.c_str(), "cached", nullptr};
  mpv::api()->command_async(core_->mpv, reply(load_, kAskSubtitle, which), args);
}

void Player::setSubtitlePlace(int percent) {
  if (percent == place_) return;
  place_ = percent;
  set("sub-pos", double(percent));
}

void Player::grabFrame() {
  if (!ready_ || !core_ || !core_->mpv) return;
  grabbing_ = load_;
  if (!inPicture_ || subtitle.none()) {
    askFrame();
    return;
  }
  // mpv's own subtitles go first, and come back once it is read.
  int off = 0;
  mpv::api()->set_property_async(core_->mpv, reply(load_, kAskHide), "sub-visibility", mpv::kFlag, &off);
}

void Player::askFrame() {
  std::lock_guard lock(core_->mutex);
  core_->grabW = turn_ % 180 ? height : width;
  core_->grabH = turn_ % 180 ? width : height;
  core_->grabTurn = turn_;
  core_->grab = true;
  SetEvent(core_->wake);
}

void Player::frameGrabbed() {
  if (grabbing_ == load_ && inPicture_) set("sub-visibility", true);
  grabbing_ = 0;
}

void Player::saveSound() {
  ::saveSound({volume, muted, boost});
  if (onChange) onChange();
}

void Player::setLoop(bool on) {
  loop = on;
  set("loop-file", on ? "inf" : "no");
}

// ---------------------------------------------------------------------------------------------
// Frames

void Player::setTarget(UINT w, UINT h, int turn) {
  if (!core_ || !ready_ || !w || !h) return;
  if (core_->software) turn = 0;  // mpv does not turn a picture it draws in memory
  if (turn != turn_) {
    turn_ = turn;
    turning_ = true;
    turnedAt_ = 0;
    set("video-rotate", std::to_string(turn).c_str());
  }
  // While it turns, the frame from before stays on show: the next ones may be neither one thing
  // nor the other.
  if (turning_ && (!turnedAt_ || now() - turnedAt_ < kTurnSettles)) return;
  std::lock_guard lock(core_->mutex);
  if (turning_) {
    turning_ = false;
    nextTurn_ = turn_;
    core_->wantW = w;
    core_->wantH = h;
    awaited_ = ++core_->redraw;
    SetEvent(core_->wake);
    return;
  }
  if (core_->wantW == w && core_->wantH == h) return;
  core_->wantW = w;
  core_->wantH = h;
  SetEvent(core_->wake);
}

ID2D1Bitmap1* Player::frame(Gfx& gfx) {
  if (!core_) return nullptr;
  core_->frameTold = false;  // (with no video on show too, or the thread would never tell of another frame)
  if (path_.empty()) return nullptr;
  {
    std::unique_lock lock(core_->mutex);
    if (!restarted_ || core_->drawn < awaited_ || turning_) return ready_ ? current_.Get() : nullptr;
    if (core_->serial != shown_ || !current_) takeFrame(gfx);
  }
  if (!ready_ && current_) {
    ready_ = true;
    waitingSince = 0;
    if (onReady) onReady();
  }
  return current_.Get();
}

void Player::takeFrame(Gfx& gfx) {
  core_->shown++;
  if (core_->software) uploadFrame(gfx);
  else if (core_->last >= 0) openSharedFrame(gfx);
  shown_ = core_->serial;
  frameTurn_ = nextTurn_;
}

void Player::uploadFrame(Gfx& gfx) {
  const UINT w = core_->pw, h = core_->ph;
  if (!software_ || software_->GetPixelSize().width != w || software_->GetPixelSize().height != h) {
    software_.Reset();
    gfx.dc()->CreateBitmap(
        D2D1::SizeU(w, h), core_->pixels.data(), w * 4,
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
        &software_);
  } else {
    software_->CopyFromMemory(nullptr, core_->pixels.data(), w * 4);
  }
  current_ = software_;
}

void Player::openSharedFrame(Gfx& gfx) {
  const auto& slot = core_->slots[core_->last];
  ComPtr<ID2D1Bitmap1> bitmap;
  for (auto& o : bitmaps_)
    if (o.serial == slot.id) bitmap = o.bitmap;
  if (!bitmap) {
    bitmap = gfx.shared(slot.handle);
    if (bitmaps_.size() >= kSlots) bitmaps_.erase(bitmaps_.begin());
    bitmaps_.push_back({slot.id, bitmap});
  }
  if (bitmap) current_ = bitmap;
  core_->before = core_->held;
  core_->held = core_->last;
}

void Player::deviceLost() {
  bitmaps_.clear();
  current_.Reset();
  software_.Reset();
  close();
}

// ---------------------------------------------------------------------------------------------
// Names

std::wstring formatTime(double seconds) {
  const int total = seconds > 0 ? int(seconds) : 0;
  const int h = total / 3600, m = total % 3600 / 60, s = total % 60;
  wchar_t buf[32];
  if (h) swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
  else swprintf_s(buf, L"%d:%02d", m, s);
  return buf;
}

std::wstring trackName(const VideoTrack& track, int index) {
  static const std::pair<const wchar_t*, say::Text> languages[] = {
      {L"spa", say::inSpanish}, {L"es", say::inSpanish}, {L"eng", say::inEnglish}, {L"en", say::inEnglish},
      {L"por", say::inPortuguese}, {L"pt", say::inPortuguese}, {L"fre", say::inFrench}, {L"fra", say::inFrench},
      {L"fr", say::inFrench}, {L"ger", say::inGerman}, {L"deu", say::inGerman}, {L"de", say::inGerman},
      {L"ita", say::inItalian}, {L"it", say::inItalian}, {L"jpn", say::inJapanese}, {L"ja", say::inJapanese},
      {L"kor", say::inKorean}, {L"ko", say::inKorean}, {L"chi", say::inChinese}, {L"zho", say::inChinese},
      {L"zh", say::inChinese}, {L"rus", say::inRussian}, {L"ru", say::inRussian}, {L"ara", say::inArabic},
      {L"ar", say::inArabic}, {L"nld", say::inDutch}, {L"nl", say::inDutch}, {L"dut", say::inDutch},
      {L"pol", say::inPolish}, {L"pl", say::inPolish}, {L"swe", say::inSwedish}, {L"sv", say::inSwedish},
      {L"nor", say::inNorwegian}, {L"no", say::inNorwegian}, {L"nob", say::inNorwegian}, {L"nb", say::inNorwegian},
      {L"dan", say::inDanish}, {L"da", say::inDanish}, {L"fin", say::inFinnish}, {L"fi", say::inFinnish},
      {L"tur", say::inTurkish}, {L"tr", say::inTurkish}, {L"ell", say::inGreek}, {L"el", say::inGreek},
      {L"gre", say::inGreek}, {L"heb", say::inHebrew}, {L"he", say::inHebrew}, {L"hin", say::inHindi},
      {L"hi", say::inHindi}, {L"tha", say::inThai}, {L"th", say::inThai}, {L"vie", say::inVietnamese},
      {L"vi", say::inVietnamese}, {L"ind", say::inIndonesian}, {L"id", say::inIndonesian}, {L"msa", say::inMalay},
      {L"ms", say::inMalay}, {L"may", say::inMalay}, {L"fil", say::inFilipino}, {L"tl", say::inFilipino},
      {L"ces", say::inCzech}, {L"cs", say::inCzech}, {L"cze", say::inCzech}, {L"slk", say::inSlovak},
      {L"sk", say::inSlovak}, {L"slo", say::inSlovak}, {L"slv", say::inSlovenian}, {L"sl", say::inSlovenian},
      {L"hun", say::inHungarian}, {L"hu", say::inHungarian}, {L"ron", say::inRomanian}, {L"ro", say::inRomanian},
      {L"rum", say::inRomanian}, {L"bul", say::inBulgarian}, {L"bg", say::inBulgarian}, {L"hrv", say::inCroatian},
      {L"hr", say::inCroatian}, {L"srp", say::inSerbian}, {L"sr", say::inSerbian}, {L"ukr", say::inUkrainian},
      {L"uk", say::inUkrainian}, {L"est", say::inEstonian}, {L"et", say::inEstonian}, {L"lav", say::inLatvian},
      {L"lv", say::inLatvian}, {L"lit", say::inLithuanian}, {L"lt", say::inLithuanian}, {L"isl", say::inIcelandic},
      {L"is", say::inIcelandic}, {L"ice", say::inIcelandic}, {L"cat", say::inCatalan}, {L"ca", say::inCatalan},
      {L"glg", say::inGalician}, {L"gl", say::inGalician}, {L"eus", say::inBasque}, {L"eu", say::inBasque},
      {L"baq", say::inBasque}, {L"lat", say::inLatin}, {L"la", say::inLatin}, {L"fas", say::inPersian},
      {L"fa", say::inPersian}, {L"per", say::inPersian}, {L"tam", say::inTamil}, {L"ta", say::inTamil},
      {L"tel", say::inTelugu}, {L"te", say::inTelugu}, {L"ben", say::inBengali}, {L"bn", say::inBengali},
      {L"urd", say::inUrdu}, {L"ur", say::inUrdu}};
  std::wstring language = track.lang;
  // ("es-419" and "pt-BR" go by their language.)
  const std::wstring tag = lower(track.lang.substr(0, track.lang.find(L'-')));
  for (auto& [code, name] : languages)
    if (tag == code) language = name();
  if (track.title.empty()) return language.empty() ? say::with(say::trackNumber, std::to_wstring(index + 1)) : language;
  if (!language.empty() && track.title.find(language) == std::wstring::npos) return track.title + L" (" + language + L")";
  return track.title;
}

std::wstring subtitleFileName(const std::wstring& video, const std::wstring& file) {
  const std::wstring name = file.substr(file.find_last_of(L'\\') + 1);
  std::wstring stem = video.substr(video.find_last_of(L'\\') + 1);
  stem = stem.substr(0, stem.find_last_of(L'.')) + L".";
  return name.size() > stem.size() && lower(name.substr(0, stem.size())) == lower(stem) ? name.substr(stem.size()) : name;
}

std::wstring rateName(double rate) {
  wchar_t buf[16];
  swprintf_s(buf, L"%g", rate);
  std::wstring s = buf;
  for (auto& c : s)
    if (c == L'.') c = say::decimalMark()[0];
  return s + L"×";
}

// Still pictures of a video, for the library's cards and the seek bar's preview: a small instance
// that draws in memory, on the caller's thread

namespace {

class Stills {
 public:
  explicit Stills(const std::atomic<bool>& quit) : quit_(quit) {}
  ~Stills() {
    if (context_) mpv::api()->render_context_free(context_);
    if (h_) mpv::api()->terminate_destroy(h_);
  }
  UINT width = 0, height = 0;  // as it shows, upright
  double duration = 0;

  // `start` (as mpv's --start, "10%") opens it there, at the key frame before: one wait instead of
  // two, and nothing decoded on the way (a fifth of the time of going there frame by frame).
  bool open(const std::wstring& path, const char* decoder, const char* start = nullptr) {
    const mpv::Api* a = mpv::api();
    h_ = mpv::open({{"ao", "null"}, {"aid", "no"}, {"pause", "yes"}, {"hwdec", decoder}, {"keep-open", "yes"},
                    {"vd-lavc-threads", "2"}, {"demuxer-max-bytes", "16MiB"}, {"start", start ? start : "none"},
                    {"hr-seek", start ? "no" : "absolute"}});
    mpv::RenderParam params[] = {{mpv::kRenderApiType, (void*)"sw"}, {mpv::kRenderEnd, nullptr}};
    if (!h_ || a->render_context_create(&context_, h_, params) < 0) return false;
    const std::string file = narrow(longPath(plainPath(path)));
    const char* load[] = {"loadfile", file.c_str(), nullptr};
    a->command(h_, load);
    if (!arrive(kArriveWait)) return false;
    mpv::Node node{};
    if (a->get_property(h_, "video-params", mpv::kNode, &node) < 0) return false;
    shownSize(node, width, height);
    turn_ = turnOf(node);
    a->free_node_contents(&node);
    return width && height;
  }

  // Goes to that second, or (not `exact`, much lighter) to the key frame before it.
  bool seek(double at, bool exact) {
    char to[32];
    snprintf(to, sizeof to, "%.3f", at);
    const char* seek[] = {"seek", to, exact ? "absolute+exact" : "absolute+keyframes", nullptr};
    return mpv::api()->command(h_, seek) >= 0 && arrive(kArriveWait);
  }

  bool draw(UINT w, UINT h, std::vector<uint8_t>& pixels) {
    if (!drawInMemory(context_, turn_, w, h, 0, raw_, made_)) return false;
    for (auto& p : made_) p |= kOpaque;
    pixels.resize(made_.size() * 4);
    memcpy(pixels.data(), made_.data(), pixels.size());
    return true;
  }

 private:
  static constexpr double kArriveWait = 20;  // seconds a file or a seek may take

  // Until the frame it goes to is there, so many seconds at most.
  bool arrive(double most) {
    const mpv::Api* a = mpv::api();
    const double start = now();
    while (!quit_ && now() - start < most) {
      // mpv waits for its frames to be drawn. (A millisecond at a time: with ten, a thumbnail took a
      // fifth longer.)
      if (a->render_context_update(context_) & mpv::kUpdateFrame) drawInMemory(context_, 0, 16, 16, 0, raw_, made_);
      const mpv::Event* e = a->wait_event(h_, 0.001);
      if (e->id == mpv::kEndFile || e->id == mpv::kShutdown) return false;
      if (e->id == mpv::kFileLoaded) {
        mpv::Node tracks{};
        a->get_property(h_, "duration", mpv::kDouble, &duration);
        if (a->get_property(h_, "track-list", mpv::kNode, &tracks) >= 0) {
          const bool any = hasVideo(readTracks(tracks));
          a->free_node_contents(&tracks);
          if (!any) return false;
        }
      }
      if (e->id == mpv::kPlaybackRestart) return true;
    }
    return false;
  }

  const std::atomic<bool>& quit_;
  mpv::Handle* h_ = nullptr;
  mpv::RenderContext* context_ = nullptr;
  int turn_ = 0;
  std::vector<uint8_t> raw_;
  std::vector<uint32_t> made_;
};

// Seen at its thumbnail's size: under 14 levels of 255 on average (green counting twice), in a
// pixel out of four.
bool allButBlack(const std::vector<uint8_t>& bgra) {
  constexpr size_t kStep = 16;  // bytes: every fourth pixel
  constexpr int kDarkest = 14;
  uint64_t light = 0;
  for (size_t i = 0; i + 3 < bgra.size(); i += kStep) light += bgra[i] + bgra[i + 1] * 2 + bgra[i + 2];
  return light < bgra.size() / kStep * 4 * kDarkest;
}

}  // namespace

bool videoThumb(const std::wstring& path, UINT side, const std::atomic<bool>& quit, UINT& width, UINT& height,
                std::vector<uint8_t>& pixels, double& duration) {
  if (!mpv::api()) return false;
  // The key frame before a tenth of the way in: 40 ms a video, where the very frame there took 230
  // (and decoding on the graphics card 280: starting its decoder costs more than one frame does).
  Stills stills(quit);
  if (!stills.open(path, "no", "10%")) return false;
  duration = stills.duration;
  const double k = std::min(1.0, double(side) / std::min(stills.width, stills.height));
  width = pixelSide(stills.width * k);
  height = pixelSide(stills.height * k);
  if (!stills.draw(width, height, pixels)) return false;
  // A key frame that is all but black (a video that fades in, opened at its start) says nothing:
  // then the frame a tenth of the way in itself, 30 s in at most.
  constexpr double kShare = 0.1, kLatest = 30, kShortest = 0.05;
  const double at = std::min(duration * kShare, kLatest);
  if (allButBlack(pixels) && at > kShortest && stills.seek(at, true)) {
    std::vector<uint8_t> later;
    if (stills.draw(width, height, later)) pixels = std::move(later);
  }
  return true;
}

// ---------------------------------------------------------------------------------------------
// The seek bar's preview

std::shared_ptr<Storyboard> Storyboard::start(HWND hwnd, const Entry& video, double duration, UINT shownW, UINT shownH,
                                              float scale) {
  auto board = std::make_shared<Storyboard>();
  // 160 px wide; a tall video's are smaller, so the preview never covers half the screen.
  constexpr double kWidest = 160, kTallest = 96;
  const double k = std::min(kWidest / shownW, kTallest / shownH);
  board->w = pixelSide(shownW * k * scale);
  board->h = pixelSide(shownH * k * scale);
  board->interval = std::max(1.0, duration / kMost);
  board->pictures.resize(std::max(1, std::min(kMost, int(std::ceil(duration / board->interval)))));
  gCores++;
  std::thread([board, hwnd, video] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    board->make(hwnd, video);
    CoUninitialize();
    gCores--;
  }).detach();
  return board;
}

void Storyboard::make(HWND hwnd, const Entry& video) {
  // Kept in the thumbnails' cache as one picture, ten to a row.
  constexpr int kPerRow = 10;
  const int count = int(pictures.size()), rows = (count + kPerRow - 1) / kPerRow;
  const size_t line = size_t(w) * 4;
  const auto inSheet = [&](int i, UINT y) { return (size_t(i / kPerRow * h + y) * kPerRow + i % kPerRow) * line; };
  const std::wstring file =
      cachePath(thumbKey(video) + L"|tira " + std::to_wstring(w) + L"x" + std::to_wstring(h), L"jpg");
  Thumb sheet;
  if (readCached(file, sheet) && sheet.width == w * kPerRow && sheet.height == h * rows) {
    std::lock_guard lock(mutex);
    for (int i = 0; i < count; i++) {
      pictures[i].resize(line * h);
      for (UINT y = 0; y < h; y++) memcpy(&pictures[i][y * line], &sheet.pixels[inSheet(i, y)], line);
    }
    PostMessageW(hwnd, WM_APP_BOARD, 0, 0);
    return;
  }
  // One at a time: the one for another video is given up as it goes.
  static std::mutex turn;
  std::lock_guard mine(turn);
  if (quit || !mpv::api()) return;
  const double began = now();
  Stills stills(quit);
  if (!stills.open(video.path, copyingDecoder())) return;
  // First the one under the mouse, then all along the video, ever closer.
  std::vector<int> order;
  for (int step = 16; step; step /= 2)
    for (int i = 0; i < count; i += step)
      if (std::find(order.begin(), order.end(), i) == order.end()) order.push_back(i);
  std::vector<uint8_t> pixels;
  while (!order.empty() && !quit) {
    auto at = std::find(order.begin(), order.end(), wanted.load());
    if (at == order.end()) at = order.begin();
    const int i = *at;
    order.erase(at);
    if (!stills.seek(i * interval, false) || !stills.draw(w, h, pixels)) return;
    {
      std::lock_guard lock(mutex);
      pictures[i] = pixels;
    }
    PostMessageW(hwnd, WM_APP_BOARD, 0, 0);
  }
  if (quit) return;
  logLine("preview: %d pictures in %.1f s", count, now() - began);
  sheet = {};
  sheet.width = w * kPerRow;
  sheet.height = h * rows;
  sheet.pixels.assign(line * kPerRow * h * rows, 0);
  for (int i = 0; i < count; i++)
    for (UINT y = 0; y < h; y++) memcpy(&sheet.pixels[inSheet(i, y)], &pictures[i][y * line], line);
  writeCached(file, sheet);
}

int Storyboard::nearest(int index) {
  std::lock_guard lock(mutex);
  for (int d = 0; d < int(pictures.size()); d++)
    for (int i : {index - d, index + d})
      if (i >= 0 && i < int(pictures.size()) && !pictures[i].empty()) return i;
  return -1;
}
