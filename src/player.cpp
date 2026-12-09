// The thread behind the player draws with mpv's OpenGL renderer straight into a Direct3D texture
// (WGL_NV_DX_interop, which NVIDIA, AMD and Intel offer), copies each finished frame into one of a
// few textures shared with the window's device, and tells the window. Where the two cannot share
// textures (a virtual machine, no graphics driver), mpv draws in memory instead and the window
// uploads each frame.
#include "player.h"

#include "anim.h"

#include "actions.h"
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

const wchar_t* kDamaged = L"No se pudo reproducir este video. Puede estar dañado.";
const wchar_t* kNoEngine = L"No se pudo iniciar el motor de video.";

constexpr int kSlots = 4;  // the last frame, the one the window draws, the one before it, and a free one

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
  std::atomic<bool> failed{false};

  std::mutex mutex;
  // What the window asks for: the frames' size, and the number of the redraw it waits for.
  UINT wantW = 64, wantH = 36;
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
    return interop && fence && resize(64, 36);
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
    if (now() - start > 1) return false;
    Sleep(0);
  }
  if (gl.device->GetDeviceRemovedReason() != S_OK) return false;
  std::lock_guard lock(core.mutex);
  core.last = at;
  core.serial++;
  core.drawn = redraw;
  return true;
}

bool drawInMemory(mpv::RenderContext* context, int turn, UINT w, UINT h, int block, std::vector<uint8_t>& raw,
                  std::vector<uint32_t>& out);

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
  } else {
    if (!gl.resize(w, h) || !gl.dxLock(gl.interop, 1, &gl.object)) return false;
    int block = 0;
    mpv::GlFbo fbo{int(gl.fbo), int(w), int(h), int(kRgba8)};
    mpv::RenderParam params[] = {{mpv::kRenderGlFbo, &fbo}, {mpv::kRenderBlockForTime, &block}, {mpv::kRenderEnd, nullptr}};
    const int done = mpv::api()->render_context_render(context, params);
    glFlush();
    gl.dxUnlock(gl.interop, 1, &gl.object);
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
  }
  if (back % 180) std::swap(w, h);
  pixels = turnedBy(pixels, back, w, h);
  for (auto& px : pixels) px |= 0xFF000000;
  out.width = w;
  out.height = h;
  out.bgra.resize(pixels.size() * 4);
  memcpy(out.bgra.data(), pixels.data(), out.bgra.size());
  return true;
}

void runCore(std::shared_ptr<VideoCore> core) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const mpv::Api* a = mpv::api();
  Gl gl;
  wchar_t forced[16] = {};
  GetEnvironmentVariableW(L"CHRONO2_VIDEO", forced, 16);  // "software": the second way, for tests
  bool software = !wcscmp(forced, L"software") || !a || !gl.start(core->adapter);
  mpv::Handle* h = nullptr;
  mpv::RenderContext* context = nullptr;
  if (a) {
    h = mpv::open({{"hwdec", software ? "auto-copy-safe" : "auto-safe"},
                   {"keep-open", "yes"},
                   {"volume-max", "200"},
                   {"audio-client-name", "Chrono"},
                   {"pause", "yes"},
                   // The hidden tests are silent.
                   {"ao", core->hidden ? "null" : "wasapi"}});
    if (h) {
      for (int tries = 0; tries < 2 && !context; tries++) {
        if (tries) software = true;
        mpv::GlInit init{glProc, nullptr};
        mpv::RenderParam params[] = {{mpv::kRenderApiType, (void*)(software ? "sw" : "opengl")},
                                     {software ? mpv::kRenderEnd : mpv::kRenderGlInit, &init},
                                     {mpv::kRenderEnd, nullptr}};
        if (a->render_context_create(&context, h, params) < 0) context = nullptr;
        if (software) break;
      }
    }
  }
  if (!context) {
    if (h) a->terminate_destroy(h);
    gl.end();
    core->failed = true;
    core->tell();
    gCores--;
    CoUninitialize();
    return;
  }
  core->software = software;
  logLine("video: %s", software ? "software" : "opengl + d3d11");
  a->render_context_set_update_callback(
      context, [](void* p) { SetEvent(static_cast<VideoCore*>(p)->wake); }, core.get());
  a->set_wakeup_callback(h, [](void* p) { static_cast<VideoCore*>(p)->tell(); }, core.get());
  // A redraw asked before the engine was ready is not missed.
  core->mpv = h;
  core->tell();

  std::vector<uint8_t> raw;
  std::vector<uint32_t> made;
  uint64_t answered = 0;
  UINT w = 0, h2 = 0;
  while (WaitForSingleObject(core->wake, INFINITE) == WAIT_OBJECT_0 && !core->quit) {
    const bool fresh = (a->render_context_update(context) & mpv::kUpdateFrame) != 0;
    UINT wantW, wantH;
    uint64_t redraw;
    int turn;
    {
      std::lock_guard lock(core->mutex);
      turn = core->turn;
      wantW = core->wantW;
      wantH = core->wantH;
      redraw = core->redraw;
    }
    if (!fresh && wantW == w && wantH == h2 && redraw == answered) {
      if (core->grab.exchange(false)) {
        auto* frame = new Frame;
        if (!readFrame(*core, gl, context, *frame)) frame->bgra.clear();
        if (!PostMessageW(core->hwnd, WM_APP_SHOT, 0, LPARAM(frame))) delete frame;
      }
      continue;
    }
    int block = fresh ? 1 : 0;
    if (software) {
      if (!drawInMemory(context, turn, wantW, wantH, block, raw, made)) continue;
      std::lock_guard lock(core->mutex);
      core->pixels.swap(made);
      core->pw = wantW;
      core->ph = wantH;
      core->serial++;
      core->drawn = redraw;
    } else {
      const bool ok = gl.resize(wantW, wantH) && gl.dxLock(gl.interop, 1, &gl.object);
      if (!ok) {
        // The card was reset: the window, which loses its device too, starts everything again.
        logLine("video: the card let go");
        core->failed = true;
        core->tell();
        break;
      }
      mpv::GlFbo fbo{int(gl.fbo), int(wantW), int(wantH), int(kRgba8)};
      mpv::RenderParam params[] = {{mpv::kRenderGlFbo, &fbo}, {mpv::kRenderBlockForTime, &block}, {mpv::kRenderEnd, nullptr}};
      const int done = a->render_context_render(context, params);
      glFlush();
      gl.dxUnlock(gl.interop, 1, &gl.object);
      if (done < 0) continue;
      if (!publish(*core, gl, redraw)) {
        logLine("video: the frame could not be shared");
        core->failed = true;
        core->tell();
        break;
      }
    }
    w = wantW;
    h2 = wantH;
    answered = redraw;
    core->tellFrame();
    if (core->grab) SetEvent(core->wake);
  }
  {
    int64_t late = 0, dropped = 0, drawn = int64_t(core->serial);
    a->get_property(h, "frame-drop-count", mpv::kInt64, &late);
    a->get_property(h, "decoder-frame-drop-count", mpv::kInt64, &dropped);
    logLine("video: %lld frames drawn, %lld shown, %lld dropped, %lld by the decoder", drawn, int64_t(core->shown), late, dropped);
  }
  while (!core->quit) WaitForSingleObject(core->wake, INFINITE);  // it failed: until the window lets go
  a->set_wakeup_callback(h, nullptr, nullptr);
  a->render_context_set_update_callback(context, nullptr, nullptr);
  a->render_context_free(context);
  a->terminate_destroy(h);
  for (auto& s : core->slots) s = {};
  gl.end();
  gCores--;
  CoUninitialize();
}

// Replies carry the load they belong to and what was asked.
enum Asked { kAskNothing, kAskLoad, kAskTracks, kAskChapters, kAskDuration, kAskParams, kAskSubtitle, kAskHide };
uint64_t reply(uint64_t load, Asked what, uint64_t which = 0) { return load << 24 | which << 4 | what; }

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

// mpv's drawing in memory leaves out the turn a file asks for (a phone's video), which its drawing
// with OpenGL makes: it is drawn lying down and turned here. Gives back w × h pixels, packed.
bool drawInMemory(mpv::RenderContext* context, int turn, UINT w, UINT h, int block, std::vector<uint8_t>& raw,
                  std::vector<uint32_t>& out) {
  const UINT dw = turned(turn) ? h : w, dh = turned(turn) ? w : h;
  size_t stride = (size_t(dw) * 4 + 63) & ~size_t(63);
  raw.resize(stride * dh + 64);
  uint8_t* start = raw.data() + (64 - reinterpret_cast<uintptr_t>(raw.data()) % 64) % 64;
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

int turnOf(const mpv::Node& params) { return (int(mpv::number(params, "rotate")) % 360 + 360) % 360; }

// Within a box, keeping its shape; never larger than it is.
void within(UINT boxW, UINT boxH, UINT& w, UINT& h) {
  const double k = std::min({1.0, double(boxW) / w, double(boxH) / h});
  w = std::max(1u, UINT(std::lround(w * k)));
  h = std::max(1u, UINT(std::lround(h * k)));
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The player

Player::~Player() { close(); }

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
  if (!core_) return;
  core_->quit = true;
  SetEvent(core_->wake);
  core_.reset();
}

void Player::waitAll() {
  for (int i = 0; i < 200 && gCores > 0; i++) Sleep(10);
}

void Player::load(HWND hwnd, Gfx& gfx, const std::wstring& path, double at, bool hidden) {
  hwnd_ = hwnd;
  hidden_ = hidden;
  if (!soundRead_ && !silent) {
    const Sound s = loadSound();
    boost = s.boost;
    volume = std::min(maxVolume(), s.volume);
    muted = s.muted;
    soundRead_ = true;
  }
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
  duration = 0;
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
  // Its subtitle files are looked up apart: on a slow drive that takes its time.
  filesKnown_ = chosen_ = kept_ || silent;
  if (!kept_ && !silent)
    std::thread([hwnd, path, load = load_] {
      auto* files = new std::vector<std::wstring>(subtitlesBeside(path));
      if (!PostMessageW(hwnd, WM_APP_SUBS, WPARAM(load), LPARAM(files))) delete files;
    }).detach();
  kept_ = false;
  // An engine that failed is replaced.
  if (core_ && core_->failed) {
    core_->quit = true;
    SetEvent(core_->wake);
    core_.reset();
  }
  if (!core_) startCore(gfx);
  else if (core_->mpv) openFile();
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
  const mpv::Api* a = mpv::api();
  set("pause", true);
  set("speed", rate);
  set("sub-pos", double(place_));
  set("video-rotate", "0");
  set("loop-file", loop ? "inf" : "no");
  set("volume", volume * 100);
  set("mute", muted);
  std::string path = narrow(longPath(plainPath(path_)));
  char options[96];
  snprintf(options, sizeof options, "sid=no,start=%.3f,aid=auto", start_);  // (mpv would keep the last video's track)
  if (silent) snprintf(options, sizeof options, "sid=no,start=%.3f,aid=no", start_);
  else if (audioId_) snprintf(options, sizeof options, "sid=no,start=%.3f,aid=%lld", start_, audioId_);
  const char* args[] = {"loadfile", path.c_str(), "replace", "-1", options, nullptr};
  a->command_async(core_->mpv, reply(load_, kAskLoad), args);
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
      path_.clear();
      ready_ = false;
      playing = false;
      hold();
      onFailed(missing ? mpv::kMissing : kNoEngine);
    }
    return;
  }
  mpv::Handle* h = core_->mpv;
  if (!h) return;
  const mpv::Api* a = mpv::api();
  if (!path_.empty() && !opened_) {
    static const std::pair<const char*, int> watched[] = {
        {"time-pos", mpv::kDouble},      {"duration", mpv::kDouble}, {"pause", mpv::kFlag},
        {"eof-reached", mpv::kFlag},     {"seeking", mpv::kFlag},    {"paused-for-cache", mpv::kFlag},
        {"aid", mpv::kInt64},            {"sub-text/ass", mpv::kString},
        {"video-out-params/rotate", mpv::kInt64}};
    for (auto& [name, format] : watched) a->observe_property(h, 0, name, format);
    openFile();
  }
  bool changed = false;
  for (;;) {
    const mpv::Event* e = a->wait_event(h, 0);
    if (!e->id) break;
    const bool mine = e->reply >> 24 == load_;
    switch (e->id) {
      case 5:  // the answer to a command: from here on, what comes is this file's
        if (mine && Asked(e->reply & 15) == kAskLoad) loading_ = load_;
        if (mine && Asked(e->reply & 15) == kAskSubtitle) {
          const size_t which = size_t(e->reply >> 4 & 0xFFFFF);
          const bool still = which < subtitleFiles.size() && subtitle.file == subtitleFiles[which];
          if (e->error < 0 && still) {
            subtitle = {};
            applySubtitle();
            changed = true;
            if (onProblem) onProblem(L"No se pudieron leer los subtítulos.");
          } else if (e->error >= 0 && !still) {
            applySubtitle();  // another one was picked while this one was read, which put it on
          }
        }
        break;
      case mpv::kSetPropertyReply:
        if (mine && Asked(e->reply & 15) == kAskHide) askFrame();
        break;
      case mpv::kEndFile:
        if (loading_ == load_ && static_cast<mpv::EventEndFile*>(e->data)->reason == 4 && !path_.empty()) {
          path_.clear();
          ready_ = false;
          playing = false;
          hold();
          if (onFailed) onFailed(kDamaged);
          return;
        }
        break;
      case mpv::kFileLoaded:
        if (loading_ != load_ || path_.empty()) break;
        a->get_property_async(h, reply(load_, kAskTracks), "track-list", mpv::kNode);
        a->get_property_async(h, reply(load_, kAskChapters), "chapter-list", mpv::kNode);
        a->get_property_async(h, reply(load_, kAskDuration), "duration", mpv::kDouble);
        break;
      case mpv::kPlaybackRestart:
        seeking_ = 0;
        if (loading_ == load_ && !path_.empty() && !restarted_)
          a->get_property_async(h, reply(load_, kAskParams), "video-params", mpv::kNode);
        changed = true;
        break;
      case mpv::kGetPropertyReply: {
        if (!mine || e->error < 0) break;
        auto* p = static_cast<mpv::EventProperty*>(e->data);
        if (p->format == mpv::kDouble) {
          duration = *static_cast<double*>(p->data);
          // Left further than it lasts now (another file took its name): from the start.
          if (!ready_ && duration > 0 && start_ > duration - 1) {
            start_ = time = 0;
            command({"seek", "0", "absolute"});
          }
        } else if (p->format == mpv::kNode) {
          const mpv::Node& node = *static_cast<mpv::Node*>(p->data);
          switch (Asked(e->reply & 15)) {
            case kAskTracks:
              tracks = readTracks(node);
              if (!hasVideo(tracks)) {
                stop();
                if (onFailed) onFailed(L"Este archivo no tiene video.");
                return;
              }
              tracksKnown_ = true;
              if (chosen_) applySubtitle();
              else chooseSubtitle();
              break;
            case kAskChapters:
              if (node.format == mpv::kArray && node.u.list)
                for (int i = 0; i < node.u.list->num; i++)
                  chapters.push_back({mpv::text(node.u.list->values[i], "title"), mpv::number(node.u.list->values[i], "time")});
              break;
            case kAskParams: {
              if (restarted_) break;
              shownSize(node, width, height);
              if (!width || !height) break;
              // Its first frame, as large as the window may show it, is asked for again: only
              // once that one comes is the video there (a frame before it may be another's).
              RECT r;
              GetClientRect(hwnd_, &r);
              UINT w = width, t = height;
              within(std::max(1l, r.right), std::max(1l, r.bottom), w, t);
              restarted_ = true;
              std::lock_guard lock(core_->mutex);
              core_->turn = turnOf(node);
              core_->wantW = w;
              core_->wantH = t;
              awaited_ = ++core_->redraw;
              SetEvent(core_->wake);
              break;
            }
            default: break;
          }
        }
        changed = true;
        break;
      }
      case mpv::kPropertyChange: {
        auto* p = static_cast<mpv::EventProperty*>(e->data);
        const std::string name = p->name;
        if (p->format == mpv::kDouble) {
          const double v = *static_cast<double*>(p->data);
          if (name == "time-pos") {
            // While it goes somewhere the bar stays there, not at the times on the way.
            if (!ended && (!seeking_ || now() - seeking_ > 2)) time = v, changed = true;
          } else if (name == "duration") {
            if (v > 0) duration = v, changed = true;
          }
        } else if (p->format == mpv::kFlag) {
          const bool v = *static_cast<int*>(p->data) != 0;
          if (name == "pause") {
            paused_ = v;
          } else if (name == "eof-reached") {
            if (v && !ended && ready_) {
              ended = true;
              playing = false;
              time = duration;  // (mpv stays at the last frame's own time)
              hold();
              if (onChange) onChange();
              if (onEnded) onEnded();
              if (path_.empty() || !ready_) return;  // it moved on to another video
              break;
            }
            if (!v) ended = false;
          } else {
            waitingSince = v ? (waitingSince ? waitingSince : now()) : 0;
          }
          playing = ready_ && !paused_ && !ended;
          hold();
          changed = true;
        } else if (p->format == mpv::kInt64 && name == "aid") {
          audioId_ = *static_cast<int64_t*>(p->data);
          changed = true;
        } else if (p->format == mpv::kInt64 && name == "video-out-params/rotate") {
          if (turning_ && *static_cast<int64_t*>(p->data) == (core_->turn + turn_) % 360) turnedAt_ = now(), changed = true;
        } else if (name == "sub-text/ass") {
          cue = p->format == mpv::kString && !inPicture_ && !subtitle.none() ? widen(*static_cast<char**>(p->data)) : L"";
          changed = true;
        }
        break;
      }
    }
  }
  if (changed && onChange) onChange();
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
  if (!ready_) return;
  time = std::max(0.0, duration > 0 ? std::min(to, duration - 0.05) : to);
  ended = false;
  seeking_ = now();
  char at[32];
  snprintf(at, sizeof at, "%.3f", time);
  command({"seek", at, "absolute"});
  if (onChange) onChange();
}

void Player::frameStep(int direction) {
  if (!ready_) return;
  ended = false;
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
  set("volume", volume * 100);
  set("mute", muted);
  saveSound();
}

void Player::toggleMute() {
  muted = !muted;
  if (!muted && volume == 0) volume = 0.5;
  set("volume", volume * 100);
  set("mute", muted);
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
  set("aid", double(track));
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
  if (turning_ && (!turnedAt_ || now() - turnedAt_ < 0.06)) return;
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
  if (!core_ || path_.empty()) return nullptr;
  core_->frameTold = false;
  uint64_t serial, drawn;
  {
    std::unique_lock lock(core_->mutex);
    serial = core_->serial;
    drawn = core_->drawn;
    if (!restarted_ || drawn < awaited_ || turning_) return ready_ ? current_.Get() : nullptr;
    if (serial != shown_ || !current_) {
      core_->shown++;
      if (core_->software) {
        const UINT w = core_->pw, h = core_->ph;
        if (!software_ || software_->GetPixelSize().width != w || software_->GetPixelSize().height != h) {
          software_.Reset();
          gfx.dc()->CreateBitmap(
              D2D1::SizeU(w, h), core_->pixels.data(), w * 4,
              D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                                      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
              &software_);
        } else {
          software_->CopyFromMemory(nullptr, core_->pixels.data(), w * 4);
        }
        current_ = software_;
      } else if (core_->last >= 0) {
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
      shown_ = serial;
      frameTurn_ = nextTurn_;
    }
  }
  if (!ready_ && current_) {
    ready_ = true;
    waitingSince = 0;
    if (onReady) onReady();
  }
  return current_.Get();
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
  static const std::pair<const wchar_t*, const wchar_t*> languages[] = {
      {L"spa", L"Español"},  {L"es", L"Español"},   {L"eng", L"Inglés"},    {L"en", L"Inglés"},
      {L"por", L"Portugués"}, {L"pt", L"Portugués"}, {L"fre", L"Francés"},   {L"fra", L"Francés"},
      {L"fr", L"Francés"},   {L"ger", L"Alemán"},   {L"deu", L"Alemán"},    {L"de", L"Alemán"},
      {L"ita", L"Italiano"}, {L"it", L"Italiano"},  {L"jpn", L"Japonés"},   {L"ja", L"Japonés"},
      {L"kor", L"Coreano"},  {L"ko", L"Coreano"},   {L"chi", L"Chino"},     {L"zho", L"Chino"},
      {L"zh", L"Chino"},     {L"rus", L"Ruso"},     {L"ru", L"Ruso"},
      // Chrono 1 left these as their codes.
      {L"ara", L"Árabe"}, {L"ar", L"Árabe"}, {L"nld", L"Neerlandés"}, {L"nl", L"Neerlandés"}, {L"dut", L"Neerlandés"},
      {L"pol", L"Polaco"}, {L"pl", L"Polaco"}, {L"swe", L"Sueco"}, {L"sv", L"Sueco"}, {L"nor", L"Noruego"},
      {L"no", L"Noruego"}, {L"nob", L"Noruego"}, {L"nb", L"Noruego"}, {L"dan", L"Danés"}, {L"da", L"Danés"},
      {L"fin", L"Finés"}, {L"fi", L"Finés"}, {L"tur", L"Turco"}, {L"tr", L"Turco"}, {L"ell", L"Griego"},
      {L"el", L"Griego"}, {L"gre", L"Griego"}, {L"heb", L"Hebreo"}, {L"he", L"Hebreo"}, {L"hin", L"Hindi"},
      {L"hi", L"Hindi"}, {L"tha", L"Tailandés"}, {L"th", L"Tailandés"}, {L"vie", L"Vietnamita"},
      {L"vi", L"Vietnamita"}, {L"ind", L"Indonesio"}, {L"id", L"Indonesio"}, {L"msa", L"Malayo"}, {L"ms", L"Malayo"},
      {L"may", L"Malayo"}, {L"fil", L"Filipino"}, {L"tl", L"Filipino"}, {L"ces", L"Checo"}, {L"cs", L"Checo"},
      {L"cze", L"Checo"}, {L"slk", L"Eslovaco"}, {L"sk", L"Eslovaco"}, {L"slo", L"Eslovaco"}, {L"slv", L"Esloveno"},
      {L"sl", L"Esloveno"}, {L"hun", L"Húngaro"}, {L"hu", L"Húngaro"}, {L"ron", L"Rumano"}, {L"ro", L"Rumano"},
      {L"rum", L"Rumano"}, {L"bul", L"Búlgaro"}, {L"bg", L"Búlgaro"}, {L"hrv", L"Croata"}, {L"hr", L"Croata"},
      {L"srp", L"Serbio"}, {L"sr", L"Serbio"}, {L"ukr", L"Ucraniano"}, {L"uk", L"Ucraniano"}, {L"est", L"Estonio"},
      {L"et", L"Estonio"}, {L"lav", L"Letón"}, {L"lv", L"Letón"}, {L"lit", L"Lituano"}, {L"lt", L"Lituano"},
      {L"isl", L"Islandés"}, {L"is", L"Islandés"}, {L"ice", L"Islandés"}, {L"cat", L"Catalán"}, {L"ca", L"Catalán"},
      {L"glg", L"Gallego"}, {L"gl", L"Gallego"}, {L"eus", L"Vasco"}, {L"eu", L"Vasco"}, {L"baq", L"Vasco"},
      {L"lat", L"Latín"}, {L"la", L"Latín"}, {L"fas", L"Persa"}, {L"fa", L"Persa"}, {L"per", L"Persa"},
      {L"tam", L"Tamil"}, {L"ta", L"Tamil"}, {L"tel", L"Telugu"}, {L"te", L"Telugu"}, {L"ben", L"Bengalí"},
      {L"bn", L"Bengalí"}, {L"urd", L"Urdu"}, {L"ur", L"Urdu"}};
  std::wstring language = track.lang;
  // ("es-419" and "pt-BR" go by their language.)
  const std::wstring tag = lower(track.lang.substr(0, track.lang.find(L'-')));
  for (auto& [code, name] : languages)
    if (tag == code) language = name;
  if (track.title.empty()) return language.empty() ? L"Pista " + std::to_wstring(index + 1) : language;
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
    if (c == L'.') c = L',';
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
    if (!arrive(20)) return false;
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
    return mpv::api()->command(h_, seek) >= 0 && arrive(20);
  }

  bool draw(UINT w, UINT h, std::vector<uint8_t>& pixels) {
    if (!drawInMemory(context_, turn_, w, h, 0, raw_, made_)) return false;
    for (auto& p : made_) p |= 0xFF000000;
    pixels.resize(made_.size() * 4);
    memcpy(pixels.data(), made_.data(), pixels.size());
    return true;
  }

 private:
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
  width = std::max(1u, UINT(std::lround(stills.width * k)));
  height = std::max(1u, UINT(std::lround(stills.height * k)));
  if (!stills.draw(width, height, pixels)) return false;
  // A key frame that is all but black (a video that fades in, opened at its start) says nothing:
  // then the frame a tenth of the way in itself, 30 s in at most.
  uint64_t light = 0;
  for (size_t i = 0; i + 3 < pixels.size(); i += 16) light += pixels[i] + pixels[i + 1] * 2 + pixels[i + 2];
  const double at = std::min(duration * 0.1, 30.0);
  if (light < pixels.size() / 16 * 4 * 14 && at > 0.05 && stills.seek(at, true)) {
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
  const double k = std::min(160.0 / shownW, 96.0 / shownH);
  board->w = std::max(1u, UINT(std::lround(shownW * k * scale)));
  board->h = std::max(1u, UINT(std::lround(shownH * k * scale)));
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
  const int count = int(pictures.size()), rows = (count + 9) / 10;
  const size_t line = size_t(w) * 4;
  // Kept in the thumbnails' cache as one picture, ten to a row.
  const std::wstring file =
      cachePath(thumbKey(video) + L"|tira " + std::to_wstring(w) + L"x" + std::to_wstring(h), L"jpg");
  Thumb sheet;
  if (readCached(file, sheet) && sheet.width == w * 10 && sheet.height == h * rows) {
    std::lock_guard lock(mutex);
    for (int i = 0; i < count; i++) {
      pictures[i].resize(line * h);
      for (UINT y = 0; y < h; y++)
        memcpy(&pictures[i][y * line], &sheet.pixels[(size_t(i / 10 * h + y) * 10 + i % 10) * line], line);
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
  if (!stills.open(video.path, "auto-copy-safe")) return;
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
  sheet.width = w * 10;
  sheet.height = h * rows;
  sheet.pixels.assign(line * 10 * h * rows, 0);
  for (int i = 0; i < count; i++)
    for (UINT y = 0; y < h; y++)
      memcpy(&sheet.pixels[(size_t(i / 10 * h + y) * 10 + i % 10) * line], &pictures[i][y * line], line);
  writeCached(file, sheet);
}

int Storyboard::nearest(int index) {
  std::lock_guard lock(mutex);
  for (int d = 0; d < int(pictures.size()); d++)
    for (int i : {index - d, index + d})
      if (i >= 0 && i < int(pictures.size()) && !pictures[i].empty()) return i;
  return -1;
}
