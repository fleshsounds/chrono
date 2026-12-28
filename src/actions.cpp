// The photo's actions (actions.h).
#include "actions.h"

#include "edit_files.h"
#include "image.h"
#include "player.h"
#include "thumbs.h"
#include "webp.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <atomic>
#include <chrono>
#include <thread>

namespace actions {
namespace {

constexpr uint64_t kDecodeLimit = 512ull << 20;  // media::DECODE_LIMIT
// JPEG has no transparency, and a lower quality leaves visible blocks (Chrono 1: 92).
constexpr float kJpegQuality = 0.92f;
const wchar_t* const kTempSuffix = L".chrono-tmp";  // a file being written, beside its destination

// A photo of a hundred megapixels on a slow disk takes its time; one that hangs is let go.
constexpr ULONGLONG kJobsAtMostMs = 120000;
constexpr DWORD kJobsCheckMs = 10;
std::atomic<int> gJobs{0};

void post(HWND reply, std::wstring error, std::wstring done) {
  auto* d = new ActionDone{std::move(error), std::move(done)};
  if (!PostMessageW(reply, WM_APP_ACTION, 0, reinterpret_cast<LPARAM>(d))) delete d;
}

// A worker with COM, as WIC needs.
template <class F>
void work(F f) {
  jobBegins();
  std::thread([f] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    f();
    releaseWic();
    CoUninitialize();
    jobEnds();
  }).detach();
}

// The photo's first frame, upright and in straight BGRA, `width` wide (0: its own size).
struct Pixels {
  UINT w = 0, h = 0;
  std::vector<uint8_t> bgra;  // rows of w * 4 bytes
  bool opaque = true;
};

bool allOpaque(const std::vector<uint8_t>& bgra) {
  for (size_t i = 3; i < bgra.size(); i += 4)
    if (bgra[i] != 255) return false;
  return true;
}

bool openFirstFrame(IWICImagingFactory* f, const std::wstring& path, ComPtr<IWICBitmapDecoder>& decoder,
                    ComPtr<IWICBitmapFrameDecode>& frame) {
  return f &&
         SUCCEEDED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) &&
         SUCCEEDED(decoder->GetFrame(0, &frame));
}

// `source` at w × h, smoothed; null when it cannot be.
ComPtr<IWICBitmapSource> scaled(IWICImagingFactory* f, const ComPtr<IWICBitmapSource>& source, UINT w, UINT h) {
  ComPtr<IWICBitmapScaler> scaler;
  f->CreateBitmapScaler(&scaler);
  if (FAILED(scaler->Initialize(source.Get(), w, h, WICBitmapInterpolationModeHighQualityCubic))) return nullptr;
  return scaler;
}

// What turns stored pixels upright, for each EXIF orientation (1 to 8).
const WICBitmapTransformOptions kUprightTurns[9] = {
    WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal,
    WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
    WICBitmapTransformOptions(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
    WICBitmapTransformRotate90,
    WICBitmapTransformOptions(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
    WICBitmapTransformRotate270};

// `source` turned upright as its EXIF orientation says; turning needs the pixels in memory.
ComPtr<IWICBitmapSource> upright(IWICImagingFactory* f, const ComPtr<IWICBitmapSource>& source, int orientation) {
  if (orientation <= 1) return source;
  ComPtr<IWICBitmap> held;
  ComPtr<IWICBitmapFlipRotator> turn;
  if (SUCCEEDED(f->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &held)) &&
      SUCCEEDED(f->CreateBitmapFlipRotator(&turn)) && SUCCEEDED(turn->Initialize(held.Get(), kUprightTurns[orientation])))
    return turn;
  return source;
}

bool readPixels(const std::wstring& path, UINT width, Pixels& out, std::wstring& error) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!openFirstFrame(f, path, decoder, frame)) {
    error = say::cannotReadPicture();
    return false;
  }
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) {
    error = say::cannotReadPicture();
    return false;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  const int orientation = exifOrientation(frame.Get(), container);
  // A giant photo is never held whole: it can only be made smaller, read a few rows at a time and
  // made upright after that.
  const bool giant = uint64_t(w) * h * 4 > kDecodeLimit;
  const bool sideways = orientation >= 5;
  const UINT upW = sideways ? h : w, upH = sideways ? w : h;
  const UINT smallH = width ? std::max<UINT>(1, UINT(std::lround(double(upH) * width / upW))) : 0;
  if (giant && (!width || width >= upW || uint64_t(width) * smallH * 4 > kDecodeLimit)) {
    error = say::tooLargeButResizes();
    return false;
  }
  ComPtr<IWICBitmapSource> source = toDisplay(frame.Get(), frame.Get(), GUID_WICPixelFormat32bppBGRA);
  if (!source) {
    error = say::cannotReadPicture();
    return false;
  }
  if (giant) {
    source = scaled(f, source, sideways ? smallH : width, sideways ? width : smallH);
    if (!source) {
      error = say::cannotResize();
      return false;
    }
    width = 0;  // done
  }
  source = upright(f, source, orientation);
  source->GetSize(&w, &h);
  if (width && width != w) {
    const UINT th = std::max<UINT>(1, UINT(std::lround(double(h) * width / w)));
    source = scaled(f, source, width, th);
    if (!source) {
      error = say::cannotResize();
      return false;
    }
    w = width;
    h = th;
  }
  out.w = w;
  out.h = h;
  out.bgra.resize(size_t(w) * h * 4);
  if (FAILED(source->CopyPixels(nullptr, w * 4, UINT(out.bgra.size()), out.bgra.data()))) {
    error = say::cannotReadPicture();
    return false;
  }
  out.opaque = allOpaque(out.bgra);
  return true;
}

void writeOption(IPropertyBag2* props, const wchar_t* name, VARIANT& value) {
  PROPBAG2 option{};
  option.pstrName = const_cast<wchar_t*>(name);
  props->Write(1, &option, &value);
}

// The pixels as a file of `container`'s format, in memory. In a JPEG, which has no transparency, what
// shows through is white, as on the cards.
bool encode(const Pixels& px, const GUID& container, std::vector<uint8_t>& bytes) {
  if (container == GUID_ContainerFormatJpeg && !px.opaque) {
    Pixels paper = px;
    layOnWhite(paper.bgra);
    paper.opaque = true;
    return encode(paper, container, bytes);
  }
  IWICImagingFactory* f = wicFactory();
  ComPtr<IStream> stream;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(f->CreateEncoder(container, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
    return false;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> props;
  if (FAILED(encoder->CreateNewFrame(&frame, &props))) return false;
  const bool jpeg = container == GUID_ContainerFormatJpeg, bmp = container == GUID_ContainerFormatBmp,
             gif = container == GUID_ContainerFormatGif;
  VARIANT v;
  VariantInit(&v);
  if (jpeg) {
    v.vt = VT_R4;
    v.fltVal = kJpegQuality;
    writeOption(props.Get(), L"ImageQuality", v);
  } else if (bmp && !px.opaque) {
    v.vt = VT_BOOL;
    v.boolVal = VARIANT_TRUE;
    writeOption(props.Get(), L"EnableV5Header32bppBGRA", v);
  }
  if (FAILED(frame->Initialize(props.Get())) || FAILED(frame->SetSize(px.w, px.h))) return false;
  ComPtr<IWICBitmap> bitmap;
  if (FAILED(f->CreateBitmapFromMemory(px.w, px.h, GUID_WICPixelFormat32bppBGRA, px.w * 4, UINT(px.bgra.size()),
                                       const_cast<uint8_t*>(px.bgra.data()), &bitmap)))
    return false;
  ComPtr<IWICBitmapSource> source = bitmap;
  WICPixelFormatGUID want = jpeg || (bmp && px.opaque) ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
  ComPtr<IWICPalette> palette;
  if (gif) {
    want = GUID_WICPixelFormat8bppIndexed;
    f->CreatePalette(&palette);
    if (FAILED(palette->InitializeFromBitmap(bitmap.Get(), 256, !px.opaque))) return false;
    frame->SetPalette(palette.Get());
  }
  WICPixelFormatGUID format = want;
  if (FAILED(frame->SetPixelFormat(&format))) return false;
  if (format != GUID_WICPixelFormat32bppBGRA) {
    ComPtr<IWICFormatConverter> conv;
    f->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(bitmap.Get(), format, WICBitmapDitherTypeNone, palette.Get(), 0,
                                WICBitmapPaletteTypeCustom)))
      return false;
    source = conv;
  }
  if (FAILED(frame->WriteSource(source.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    return false;
  HGLOBAL mem = nullptr;
  if (FAILED(GetHGlobalFromStream(stream.Get(), &mem))) return false;
  STATSTG st{};
  stream->Stat(&st, STATFLAG_NONAME);
  const void* data = GlobalLock(mem);
  bytes.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + st.cbSize.QuadPart);
  GlobalUnlock(mem);
  return true;
}

bool jpegExt(const std::wstring& e) { return e == L"jpg" || e == L"jpeg" || e == L"jfif"; }

// The WIC container that writes `ext` (WebP has an encoder of its own); false for one Chrono doesn't write.
bool wicContainer(const std::wstring& ext, GUID& container) {
  if (jpegExt(ext)) container = GUID_ContainerFormatJpeg;
  else if (ext == L"png") container = GUID_ContainerFormatPng;
  else if (ext == L"bmp") container = GUID_ContainerFormatBmp;
  else if (ext == L"tif" || ext == L"tiff") container = GUID_ContainerFormatTiff;
  else if (ext == L"gif") container = GUID_ContainerFormatGif;
  else return false;
  return true;
}

bool writeFile(const std::wstring& path, const std::vector<uint8_t>& bytes) {
  HANDLE h = CreateFileW(longPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(h, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size() &&
                  FlushFileBuffers(h);
  CloseHandle(h);
  return ok;
}

}  // namespace

// media::export: a copy of the photo at `dest` (never over the photo itself), re-encoded in the
// destination's format or at another width when needed, written aside and moved into place.
std::wstring exportTo(const std::wstring& path, const std::wstring& dest, UINT width) {
  if (sameOnDisk(path, dest)) return say::nameOfOriginal();
  // Nor the original the editor keeps of it.
  if (sameOnDisk(edit::backupOf(path), dest)) return say::nameOfKeptOriginal();
  const std::wstring from = extensionOf(path), to = extensionOf(dest);
  const std::wstring temp = dest + kTempSuffix;
  std::wstring error;
  bool written = false;
  if (!width && (to == from || (jpegExt(to) && jpegExt(from)))) {
    if (!CopyFileW(longPath(path).c_str(), longPath(temp).c_str(), FALSE)) error = winError(GetLastError());
    else written = true;
  } else {
    GUID container{};
    const bool webp = to == L"webp";
    if (!webp && !wicContainer(to, container)) return say::pickFormat();
    if (!decodable(from)) return say::onlyAsCopy();
    Pixels px;
    if (!readPixels(path, width, px, error)) return error;
    std::vector<uint8_t> bytes;
    if (webp ? !encodeWebpLossless(px.bgra.data(), px.w, px.h, px.w * 4, bytes) : !encode(px, container, bytes))
      error = say::notConverted();
    else if (!writeFile(temp, bytes))
      error = winError(GetLastError());
    else
      written = true;
  }
  if (written && !MoveFileExW(longPath(temp).c_str(), longPath(dest).c_str(), MOVEFILE_REPLACE_EXISTING)) {
    error = winError(GetLastError());
    written = false;
  }
  if (!written) {
    DeleteFileW(longPath(temp).c_str());
    return say::with(say::cannotSavePicture, error);
  }
  return L"";
}

namespace {

std::wstring shellVerb(const std::wstring& path, const wchar_t* verb) {
  SHELLEXECUTEINFOW info{sizeof info};
  info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  info.lpVerb = verb;
  const std::wstring file = plainPath(path);
  info.lpFile = file.c_str();
  info.nShow = SW_SHOWNORMAL;
  if (ShellExecuteExW(&info) && reinterpret_cast<INT_PTR>(info.hInstApp) > 32) return L"";
  // "openas" may be missing; Windows' own "Abrir con" dialog then.
  if (wcscmp(verb, L"openas") == 0) {
    OPENASINFO oa{file.c_str(), nullptr, OAIF_EXEC | OAIF_ALLOW_REGISTRATION};
    if (SUCCEEDED(SHOpenWithDialog(nullptr, &oa))) return L"";
  }
  return say::windowsCannot();
}

HWND gHolder = nullptr;  // who holds the mouse in a hidden test

}  // namespace

bool gDry = false;

void holdMouse(HWND hwnd) {
  if (gDry) gHolder = hwnd;
  else SetCapture(hwnd);
}
bool holdsMouse(HWND hwnd) { return gDry ? gHolder == hwnd : GetCapture() == hwnd; }
void freeMouse(HWND hwnd) {
  if (!holdsMouse(hwnd)) return;
  gHolder = nullptr;
  if (!gDry) ReleaseCapture();
}
void pointer(HCURSOR cursor) {
  if (!gDry) SetCursor(cursor);
}
UINT dpiOf(HWND hwnd) {
  wchar_t percent[8];
  if (gDry && GetEnvironmentVariableW(L"CHRONO2_SCALE", percent, 8)) return MulDiv(_wtoi(percent), 96, 100);
  return hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
}

bool intrudes(HWND hwnd) { return hwnd && (GetForegroundWindow() == hwnd || GetCapture() == hwnd || IsWindowVisible(hwnd)); }

void jobBegins() { gJobs++; }
void jobEnds() { gJobs--; }

void waitForJobs() {
  const ULONGLONG began = GetTickCount64();
  while (gJobs > 0 && GetTickCount64() - began < kJobsAtMostMs) {
    // Windows tells every window of a new wallpaper, and OLE has one of this thread's: its messages are
    // answered, or the job would wait for them.
    MsgWaitForMultipleObjects(0, nullptr, FALSE, kJobsCheckMs, QS_ALLINPUT);
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
  }
}

bool decodable(const std::wstring& ext) {
  static const wchar_t* list[] = {L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"gif", L"bmp", L"tif", L"tiff"};
  for (auto* e : list)
    if (ext == e) return true;
  return false;
}

bool wallpaperable(const std::wstring& ext) { return ext != L"svg" && ext != L"avif"; }

namespace {

// The clipboard may be busy with another program for a moment: it is tried 20 times, 25 ms apart.
constexpr int kClipboardTries = 20;
constexpr DWORD kClipboardRetryMs = 25;

// The pixels as a CF_DIBV5 (bottom-up, with alpha), for the programs that read no PNG; null when
// there is no memory for it.
HGLOBAL dibOf(const Pixels& px) {
  HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + px.bgra.size());
  if (!dib) return nullptr;
  auto* head = static_cast<BITMAPV5HEADER*>(GlobalLock(dib));
  memset(head, 0, sizeof *head);
  head->bV5Size = sizeof *head;
  head->bV5Width = LONG(px.w);
  head->bV5Height = LONG(px.h);  // bottom-up
  head->bV5Planes = 1;
  head->bV5BitCount = 32;
  head->bV5Compression = BI_BITFIELDS;
  head->bV5RedMask = 0x00FF0000;
  head->bV5GreenMask = 0x0000FF00;
  head->bV5BlueMask = 0x000000FF;
  head->bV5AlphaMask = 0xFF000000;
  head->bV5CSType = LCS_sRGB;
  head->bV5Intent = LCS_GM_IMAGES;
  uint8_t* dst = reinterpret_cast<uint8_t*>(head + 1);
  const size_t row = size_t(px.w) * 4;
  for (UINT y = 0; y < px.h; y++) memcpy(dst + (px.h - 1 - y) * row, px.bgra.data() + y * row, row);
  GlobalUnlock(dib);
  return dib;
}

HGLOBAL globalCopy(const std::vector<uint8_t>& bytes) {
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
  if (!mem) return nullptr;
  memcpy(GlobalLock(mem), bytes.data(), bytes.size());
  GlobalUnlock(mem);
  return mem;
}

// Puts the pixels on the clipboard (on a worker).
void putOnClipboard(HWND reply, const Pixels& px, const std::wstring& copied, const std::wstring& failed) {
  std::vector<uint8_t> png;
  if (!encode(px, GUID_ContainerFormatPng, png)) {
    post(reply, failed, L"");
    return;
  }
  if (gDry) {
    post(reply, L"", copied);
    return;
  }
  // A PNG for the programs that read it (transparency kept), and a bitmap for the rest.
  HGLOBAL dib = dibOf(px);
  HGLOBAL pngMem = globalCopy(png);
  bool ok = dib && pngMem;
  bool opened = false;
  for (int i = 0; ok && i < kClipboardTries && !(opened = OpenClipboard(nullptr) != FALSE); i++) Sleep(kClipboardRetryMs);
  if (opened) {
    EmptyClipboard();
    if (SetClipboardData(RegisterClipboardFormatW(L"PNG"), pngMem)) pngMem = nullptr;
    if (SetClipboardData(CF_DIBV5, dib)) dib = nullptr;
    else ok = false;
    CloseClipboard();
  }
  if (dib) GlobalFree(dib);
  if (pngMem) GlobalFree(pngMem);
  if (ok && opened) post(reply, L"", copied);
  else post(reply, failed, L"");
}

// A file's name without its extension.
std::wstring stemOf(const std::wstring& path) {
  std::wstring stem = nameOf(path);
  if (const size_t dot = stem.rfind(L'.'); dot != std::wstring::npos) stem.resize(dot);
  return stem;
}

// Windows' save dialog opens in the folder of `source`.
void startIn(IFileSaveDialog* dialog, const std::wstring& source) {
  ComPtr<IShellItem> folder;
  if (SUCCEEDED(SHCreateItemFromParsingName(folderOf(source).c_str(), nullptr, IID_PPV_ARGS(&folder))))
    dialog->SetFolder(folder.Get());
}

// Shows Windows' save dialog: false when it was closed.
bool chosenPath(IFileSaveDialog* dialog, HWND owner, std::wstring& dest) {
  if (FAILED(dialog->Show(owner))) return false;
  ComPtr<IShellItem> item;
  wchar_t* chosen = nullptr;
  if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return false;
  dest = chosen;
  CoTaskMemFree(chosen);
  return true;
}

// Where "Guardar fotograma" writes, from Windows' dialog: a PNG named after the video and the
// second, in its folder. Empty when it was closed, or when it never came (which is told to `owner`).
std::wstring pickFrameDest(HWND owner, const std::wstring& video, double at) {
  const std::wstring source = plainPath(video);
  const int second = int(at);
  wchar_t moment[32];
  swprintf_s(moment, L" %dm%02ds.png", second / 60, second % 60);
  ComPtr<IFileSaveDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
    post(owner, say::noSaveDialog(), L"");
    return L"";
  }
  const COMDLG_FILTERSPEC types[] = {{L"PNG", L"*.png"}};
  dialog->SetTitle(say::saveFrameTitle());
  dialog->SetFileName((stemOf(source) + moment).c_str());
  dialog->SetFileTypes(1, types);
  dialog->SetDefaultExtension(L"png");
  startIn(dialog.Get(), source);
  std::wstring dest;
  chosenPath(dialog.Get(), owner, dest);
  return dest;
}

}  // namespace

void copyImage(HWND reply, const std::wstring& path) {
  if (gDry) {
    work([reply] {
      Sleep(600);
      post(reply, L"", say::pictureCopied());
    });
    return;
  }
  work([=] {
    Pixels px;
    std::wstring error;
    const std::wstring failed = say::cannotCopyPicture();
    if (readPixels(path, 0, px, error)) putOnClipboard(reply, px, say::pictureCopied(), failed);
    else post(reply, failed, L"");
  });
}

void copyFrame(HWND reply, std::unique_ptr<Frame> frame) {
  auto px = std::make_shared<Pixels>(Pixels{frame->width, frame->height, std::move(frame->bgra)});
  work([=] { putOnClipboard(reply, *px, say::frameCopied(), say::cannotCopyFrame()); });
}

void saveFrame(HWND owner, const std::wstring& video, double at, std::unique_ptr<Frame> frame) {
  std::wstring dest;
  if (gDry) {  // the hidden tests show no dialog
    wchar_t to[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"CHRONO2_SAVE_FRAME", to, MAX_PATH);
    dest = to;
  } else {
    dest = pickFrameDest(owner, video, at);
  }
  if (dest.empty()) return;
  auto px = std::make_shared<Pixels>(Pixels{frame->width, frame->height, std::move(frame->bgra)});
  work([=] {
    std::wstring error;
    std::vector<uint8_t> png;
    if (sameOnDisk(video, dest)) {
      error = say::nameOfVideo();
    } else if (!encode(*px, GUID_ContainerFormatPng, png)) {
      error = say::cannotReadFrame();
    } else {
      // Written aside, then put in place.
      const std::wstring temp = dest + kTempSuffix;
      if (!writeFile(temp, png) ||
          !MoveFileExW(longPath(temp).c_str(), longPath(dest).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = say::with(say::cannotSaveFrame, winError(GetLastError()));
        DeleteFileW(longPath(temp).c_str());
      }
    }
    post(owner, error, error.empty() ? say::frameSaved() : L"");
  });
}

namespace {

// The files as Explorer hands them over (the shell's own data object: the list of files, their
// shell ids and the rest it offers), so every program that takes files from Explorer takes these.
ComPtr<IDataObject> dataFor(const std::vector<std::wstring>& paths) {
  std::vector<PIDLIST_ABSOLUTE> ids;
  for (auto& p : paths) {
    PIDLIST_ABSOLUTE id = nullptr;
    if (SUCCEEDED(SHParseDisplayName(plainPath(p).c_str(), nullptr, &id, 0, nullptr)) && id) ids.push_back(id);
  }
  ComPtr<IShellItemArray> items;
  ComPtr<IDataObject> data;
  if (!ids.empty() &&
      SUCCEEDED(SHCreateShellItemArrayFromIDLists(UINT(ids.size()), const_cast<PCIDLIST_ABSOLUTE*>(ids.data()), &items)))
    items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
  for (auto id : ids) CoTaskMemFree(id);
  return data;
}

// What the picture that follows the mouse shows: the thumbnail (premultiplied BGRA, w × h; none: a
// plain card), how many files go, and the accent's colors for their count.
struct DragLook {
  UINT w = 0, h = 0;
  const std::vector<uint8_t>* pixels = nullptr;
  size_t count = 1;
  D2D1_COLOR_F accent{}, onAccent{};
};

// The picture (premultiplied BGRA), and where in it the mouse is.
struct DragPicture {
  UINT w = 0, h = 0;
  std::vector<uint8_t> pixels;
  POINT hot{};
};

constexpr float kDragCardRadius = 10;
const D2D1_COLOR_F kDragCardPlain = rgba(236, 242, 247);  // a card with no photo, and the one behind

// A shadow of a few soft steps, each a pixel larger and fainter as they add up.
struct SoftShadow {
  int steps;
  float drop;   // how far below the box
  float alpha;  // of each step
};
constexpr SoftShadow kDragCardShadow{6, 3, .045f}, kDragCountShadow{3, 2, .07f};

// The picture's pieces, drawn once in memory.
class DragPainter {
 public:
  explicit DragPainter(ID2D1DeviceContext* dc) : dc_(dc) { dc->CreateSolidColorBrush(D2D1::ColorF(0, 0), &brush_); }

  void fill(const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color) {
    brush_->SetColor(color);
    dc_->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get());
  }
  void shadow(const D2D1_RECT_F& r, float radius, const SoftShadow& s) {
    for (int i = s.steps; i >= 1; i--)
      fill(D2D1::RectF(r.left - i, r.top - i + s.drop, r.right + i, r.bottom + i + s.drop), radius + i, rgba(0, 0, 0, s.alpha));
  }
  // The light rim just inside a rounded box's edge.
  void rim(const D2D1_RECT_F& r, float radius) {
    brush_->SetColor(rgba(255, 255, 255, .9f));
    dc_->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(r.left + .75f, r.top + .75f, r.right - .75f, r.bottom - .75f), radius - .75f, radius - .75f),
        brush_.Get(), 1.5f);
  }

  // The thumbnail covering the card `r` (`box` its size), as a card's photo does; a plain card without one.
  void photo(const D2D1_RECT_F& r, D2D1_SIZE_F box, const DragLook& look) {
    const UINT w = look.w, h = look.h;
    const float tw = box.width, th = box.height;
    ComPtr<ID2D1Bitmap> thumb;
    if (hasPhoto(look) && SUCCEEDED(dc_->CreateBitmap(
                              D2D1::SizeU(w, h), look.pixels->data(), w * 4,
                              D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &thumb))) {
      const float k = std::max(tw / w, th / h);
      ComPtr<ID2D1BitmapBrush1> picture;
      dc_->CreateBitmapBrush(
          thumb.Get(),
          D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC),
          D2D1::BrushProperties(1, D2D1::Matrix3x2F::Scale(k, k) *
                                       D2D1::Matrix3x2F::Translation(r.left + (tw - w * k) / 2, r.top + (th - h * k) / 2)),
          &picture);
      fill(r, kDragCardRadius, rgba(255, 255, 255));
      if (picture) dc_->FillRoundedRectangle(D2D1::RoundedRect(r, kDragCardRadius, kDragCardRadius), picture.Get());
    } else {
      fill(r, kDragCardRadius, kDragCardPlain);
    }
  }

  // How many files go, in a pill of the accent over the card's top right corner.
  void count(const D2D1_RECT_F& r, const DragLook& look) {
    const std::wstring text = look.count > 99 ? L"99+" : std::to_wstring(look.count);
    const float bh = 24, bw = std::max(bh, 14.f + 7.5f * text.size());
    const D2D1_RECT_F b = D2D1::RectF(r.right - bw + 9, r.top - 9, r.right + 9, r.top - 9 + bh);
    shadow(b, bh / 2, kDragCountShadow);
    fill(b, bh / 2, look.accent);
    rim(b, bh / 2);
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> format;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))) &&
        SUCCEEDED(dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL, 13, L"es-AR", &format))) {
      format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
      format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      brush_->SetColor(look.onAccent);
      dc_->DrawText(text.c_str(), UINT32(text.size()), format.Get(), D2D1::RectF(b.left, b.top - 1, b.right, b.bottom - 1), brush_.Get());
    }
  }

  static bool hasPhoto(const DragLook& look) {
    return look.w && look.h && look.pixels->size() >= size_t(look.w) * look.h * 4;
  }

 private:
  ID2D1DeviceContext* dc_;
  ComPtr<ID2D1SolidColorBrush> brush_;
};

// The thumbnail, 160 px at most either way, with the card's rounded corners, a light rim and a soft
// shadow; several files show a second card behind it and how many they are, in the accent.
bool drawDragPicture(const DragLook& look, float scale, DragPicture& out) {
  float tw = 132, th = 96;
  if (DragPainter::hasPhoto(look)) {
    const float k = 160.f / float(std::max(look.w, look.h));
    tw = std::max(56.f, look.w * k);
    th = std::max(56.f, look.h * k);
  }
  const float pad = 18;  // room for the shadow, the card behind and the count
  out.w = UINT(std::ceil((tw + pad * 2) * scale));
  out.h = UINT(std::ceil((th + pad * 2) * scale));
  out.hot = {LONG(std::lround((pad + tw / 2) * scale)), LONG(std::lround((pad + th / 2) * scale))};
  IWICImagingFactory* wic = wicFactory();
  ComPtr<ID2D1Factory1> factory;
  ComPtr<IWICBitmap> bitmap;
  ComPtr<ID2D1RenderTarget> target;
  ComPtr<ID2D1DeviceContext> dc;
  const auto props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96, 96);
  if (!wic || FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
      FAILED(wic->CreateBitmap(out.w, out.h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) ||
      FAILED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)) || FAILED(target.As(&dc)))
    return false;
  DragPainter paint(dc.Get());
  dc->BeginDraw();
  dc->Clear(D2D1::ColorF(0, 0));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
  const D2D1_RECT_F r = D2D1::RectF(pad, pad, pad + tw, pad + th);
  if (look.count > 1) {
    const D2D1_RECT_F behind = D2D1::RectF(r.left + 7, r.top + 7, r.right + 7, r.bottom + 7);
    paint.shadow(behind, kDragCardRadius, kDragCardShadow);
    paint.fill(behind, kDragCardRadius, kDragCardPlain);
    paint.rim(behind, kDragCardRadius);
  }
  paint.shadow(r, kDragCardRadius, kDragCardShadow);
  paint.photo(r, {tw, th}, look);
  paint.rim(r, kDragCardRadius);
  if (look.count > 1) paint.count(r, look);
  if (FAILED(dc->EndDraw())) return false;
  out.pixels.resize(size_t(out.w) * out.h * 4);
  return SUCCEEDED(bitmap->CopyPixels(nullptr, out.w * 4, UINT(out.pixels.size()), out.pixels.data()));
}

// A window of its own for the picture, over everything and through which the mouse passes, so
// whatever is under it still gets the files.
HWND showDragPicture(const DragPicture& p) {
  static const ATOM made = [] {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ChronoDragPicture";
    return RegisterClassW(&wc);
  }();
  POINT at{};
  GetCursorPos(&at);
  POINT place{at.x - p.hot.x, at.y - p.hot.y};
  HWND hwnd = made ? CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                     L"ChronoDragPicture", L"", WS_POPUP, place.x, place.y, int(p.w), int(p.h), nullptr,
                                     nullptr, GetModuleHandleW(nullptr), nullptr)
                   : nullptr;
  if (!hwnd) return nullptr;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = LONG(p.w);
  info.bmiHeader.biHeight = -LONG(p.h);
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  HDC screen = GetDC(nullptr);
  HDC mem = CreateCompatibleDC(screen);
  HBITMAP bmp = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  bool ok = false;
  if (mem && bmp && bits) {
    memcpy(bits, p.pixels.data(), p.pixels.size());
    HGDIOBJ old = SelectObject(mem, bmp);
    SIZE size{LONG(p.w), LONG(p.h)};
    POINT zero{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 235, AC_SRC_ALPHA};  // a little of what is under it shows
    ok = UpdateLayeredWindow(hwnd, screen, &place, &size, mem, &zero, 0, &blend, ULW_ALPHA);
    SelectObject(mem, old);
  }
  if (bmp) DeleteObject(bmp);
  if (mem) DeleteDC(mem);
  ReleaseDC(nullptr, screen);
  if (!ok) {
    DestroyWindow(hwnd);
    return nullptr;
  }
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  return hwnd;
}

// The drag's own side: it goes on while the left button is held, and the picture follows the mouse.
class DropSource final : public IDropSource {
 public:
  DropSource(HWND picture, POINT hot) : picture_(picture), hot_(hot) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (id == IID_IUnknown || id == IID_IDropSource) {
      *out = static_cast<IDropSource*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs_)); }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&refs_);
    if (!left) delete this;
    return ULONG(left);
  }
  HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
    follow();
    if (escape || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
    return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
  }
  HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override {
    follow();
    return DRAGDROP_S_USEDEFAULTCURSORS;
  }

 private:
  ~DropSource() = default;
  void follow() {
    POINT at{};
    if (picture_ && GetCursorPos(&at))
      SetWindowPos(picture_, nullptr, at.x - hot_.x, at.y - hot_.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  }
  LONG refs_ = 1;
  HWND picture_;
  POINT hot_;
};

}  // namespace

bool dragOut(HWND hwnd, const std::vector<std::wstring>& paths, UINT w, UINT h, const std::vector<uint8_t>& pixels,
             D2D1_COLOR_F accent, D2D1_COLOR_F onAccent) {
  logLine("drag: %zu files out, the first %s", paths.size(), paths.empty() ? "" : narrow(paths[0]).c_str());
  if (gDry || paths.empty()) return false;
  ComPtr<IDataObject> data = dataFor(paths);
  if (!data) return false;
  DragPicture picture;
  HWND shown = nullptr;
  if (drawDragPicture({w, h, &pixels, paths.size(), accent, onAccent}, dpiOf(hwnd) / 96.f, picture))
    shown = showDragPicture(picture);
  ComPtr<IDropSource> source;
  source.Attach(new DropSource(shown, picture.hot));
  DWORD effect = DROPEFFECT_NONE;
  const HRESULT hr = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY, &effect);
  if (shown) DestroyWindow(shown);
  logLine("drag: ended with %08lx, effect %lu, picture %ux%u %s", (unsigned long)hr, (unsigned long)effect, picture.w,
          picture.h, shown ? "shown" : "not shown");
  return hr == DRAGDROP_S_DROP;
}

int checkDragPicture(const std::wstring& png, const std::wstring& photo, size_t count, float scale, D2D1_COLOR_F accent,
                     D2D1_COLOR_F onAccent) {
  Pixels px;
  std::wstring error;
  std::vector<uint8_t> pre;
  if (!photo.empty() && photo != L"-") {
    if (!readPixels(photo, 480, px, error)) return 1;
    pre = px.bgra;
    for (size_t i = 0; i + 3 < pre.size(); i += 4)
      for (int c = 0; c < 3; c++) pre[i + c] = uint8_t(pre[i + c] * pre[i + 3] / 255);
  }
  DragPicture picture;
  if (!drawDragPicture({px.w, px.h, &pre, count, accent, onAccent}, scale, picture)) return 1;
  Pixels out;
  out.w = picture.w;
  out.h = picture.h;
  out.opaque = false;
  out.bgra = picture.pixels;
  for (size_t i = 0; i + 3 < out.bgra.size(); i += 4)
    if (const int a = out.bgra[i + 3])
      for (int c = 0; c < 3; c++) out.bgra[i + c] = uint8_t(std::min(255, out.bgra[i + c] * 255 / a));
  std::vector<uint8_t> bytes;
  if (!encode(out, GUID_ContainerFormatPng, bytes)) return 1;
  FILE* f = nullptr;
  _wfopen_s(&f, png.c_str(), L"wb");
  if (!f) return 1;
  fwrite(bytes.data(), 1, bytes.size(), f);
  fclose(f);
  return 0;
}

int checkDrag(const std::wstring& report, const std::vector<std::wstring>& paths) {
  FILE* f = nullptr;
  _wfopen_s(&f, report.c_str(), L"w, ccs=UTF-8");
  if (!f) return 1;
  ComPtr<IDataObject> data = dataFor(paths);
  if (!data) {
    fwprintf(f, L"no data object\n");
    fclose(f);
    return 1;
  }
  ComPtr<IEnumFORMATETC> formats;
  if (SUCCEEDED(data->EnumFormatEtc(DATADIR_GET, &formats))) {
    FORMATETC fe;
    while (formats->Next(1, &fe, nullptr) == S_OK) {
      wchar_t name[128] = L"";
      if (!GetClipboardFormatNameW(fe.cfFormat, name, 128)) swprintf_s(name, fe.cfFormat == CF_HDROP ? L"CF_HDROP" : L"#%u", fe.cfFormat);
      fwprintf(f, L"format: %ls\n", name);
      if (fe.ptd) CoTaskMemFree(fe.ptd);
    }
  }
  FORMATETC want{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM got{};
  int files = 0;
  if (SUCCEEDED(data->GetData(&want, &got))) {
    const HDROP drop = static_cast<HDROP>(got.hGlobal);
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; i++) {
      wchar_t path[1024];
      if (DragQueryFileW(drop, i, path, 1024)) fwprintf(f, L"file: %ls\n", path), files++;
    }
    ReleaseStgMedium(&got);
  }
  fwprintf(f, L"%d of %zu files\n", files, paths.size());
  fclose(f);
  return files == int(paths.size()) ? 0 : 1;
}

std::wstring copyPath(HWND owner, const std::wstring& path) {
  if (gDry) return L"";
  const std::wstring text = plainPath(path);
  if (!OpenClipboard(owner)) return say::cannotCopyPath();
  EmptyClipboard();
  bool ok = false;
  if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
    memcpy(GlobalLock(mem), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) GlobalFree(mem);
  }
  CloseClipboard();
  return ok ? L"" : say::cannotCopyPath();
}

namespace {

// The name of a copy of the photo: its own with `suffix`, then `ext`.
struct CopyName {
  std::wstring suffix, ext;
};

// Windows' dialog for a copy of the photo, named after it and in its folder, in `name.ext`'s format
// first and then the rest Chrono can write. False when it was closed, or with `error` when it never
// came.
bool pickDest(HWND owner, const std::wstring& path, const wchar_t* title, const CopyName& name, std::wstring& dest,
              std::wstring& error) {
  const std::wstring& ext = name.ext;
  const std::wstring source = plainPath(path);
  ComPtr<IFileSaveDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
    error = say::noSaveDialog();
    return false;
  }
  dialog->SetTitle(title);
  dialog->SetFileName((stemOf(source) + name.suffix + ext).c_str());
  startIn(dialog.Get(), source);
  struct Type {
    std::wstring name, spec, ext;
  };
  std::wstring upper = ext;
  for (auto& c : upper) c = wchar_t(towupper(c));
  std::vector<Type> types{{upper, L"*." + ext, ext}};
  if (decodable(ext)) {
    const Type all[] = {{L"JPG", L"*.jpg;*.jpeg", L"jpg"}, {L"PNG", L"*.png", L"png"}, {L"WebP", L"*.webp", L"webp"},
                        {L"BMP", L"*.bmp", L"bmp"}, {L"TIFF", L"*.tif;*.tiff", L"tif"}};
    for (auto& t : all) {
      const bool same = t.ext == ext || (t.ext == L"jpg" && jpegExt(ext)) || (t.ext == L"tif" && ext == L"tiff");
      if (!same) types.push_back(t);
    }
  }
  std::vector<COMDLG_FILTERSPEC> specs;
  for (auto& t : types) specs.push_back({t.name.c_str(), t.spec.c_str()});
  dialog->SetFileTypes(UINT(specs.size()), specs.data());
  dialog->SetFileTypeIndex(1);
  dialog->SetDefaultExtension(ext.c_str());
  return chosenPath(dialog.Get(), owner, dest);
}

}  // namespace

bool saveAs(HWND owner, std::wstring path, UINT width) {
  if (gDry) {
    post(owner, L"", say::pictureSaved());
    return true;
  }
  const std::wstring ext = extensionOf(plainPath(path));
  std::wstring dest, error;
  const CopyName name{width ? L" (" + std::to_wstring(width) + L" px)." : say::nameOfCopy(), ext};
  if (!pickDest(owner, path, width ? say::saveResizedTitle() : say::saveAs(), name, dest, error)) {
    if (!error.empty()) post(owner, error, L"");
    return false;
  }
  work([owner, path, dest, width] {
    const std::wstring error = exportTo(path, dest, width);
    post(owner, error, error.empty() ? say::pictureSaved() : L"");
  });
  return true;
}

bool pickCopy(HWND owner, const std::wstring& photo, std::wstring& dest, std::wstring& error) {
  if (gDry) {  // the hidden tests show no dialog
    wchar_t to[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"CHRONO2_SAVE_COPY", to, MAX_PATH);
    dest = to;
    return !dest.empty();
  }
  // Its own format first; an AVIF, which the editor doesn't write, goes as a JPG.
  const std::wstring ext = extensionOf(plainPath(photo));
  return pickDest(owner, photo, say::saveCopy(), {say::nameOfEditedCopy(), edit::writable(ext) ? ext : L"jpg"}, dest,
                  error);
}

std::wstring print(const std::wstring& path) { return gDry ? L"" : shellVerb(path, L"print"); }

std::wstring openWith(const std::wstring& path) { return gDry ? L"" : shellVerb(path, L"openas"); }

std::wstring defaultApps() {
  if (gDry) return L"";
  auto open = [](const wchar_t* target) {
    return INT_PTR(ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL)) > 32;
  };
  // Chrono's own page there, by the name the installer registers, or the whole list.
  if (open(L"ms-settings:defaultapps?registeredAppUser=Chrono") || open(L"ms-settings:defaultapps")) return L"";
  return say::noDefaultApps();
}

namespace {

// The default value (or `name`) of a key the installer made, when it says something else. A key
// that is not there stays that way.
bool rewrite(const std::wstring& key, const wchar_t* name, const wchar_t* text) {
  wchar_t now[128] = L"";
  DWORD size = sizeof now;
  if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, now, &size)) return false;
  if (!wcscmp(now, text)) return false;
  const DWORD bytes = DWORD((wcslen(text) + 1) * sizeof(wchar_t));
  return !RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, text, bytes);
}

}  // namespace

void nameInWindows() {
  if (gDry) return;
  std::thread([] {
    const std::wstring classes = L"Software\\Classes\\", own = L"Software\\UMA Applications\\Chrono\\Capabilities";
    const wchar_t* description = L"ApplicationDescription";
    for (auto& ext : mediaExtensions())
      rewrite(classes + L"SystemFileAssociations\\." + ext + L"\\shell\\Chrono", nullptr, say::openWithChrono());
    rewrite(own, description, say::whatChronoIs());
    bool renamed = false;
    const std::pair<const wchar_t*, const wchar_t*> kinds[] = {{L"UMA.Chrono.Image", say::chronoPicture()},
                                                               {L"UMA.Chrono.Video", say::chronoVideo()}};
    for (auto& [kind, text] : kinds) {
      renamed |= rewrite(classes + kind, nullptr, text);
      rewrite(classes + kind + L"\\Application", description, say::whatChronoIs());
    }
    // (Explorer keeps the types' names until it is told.)
    if (renamed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  }).detach();
}

namespace {

// How Windows lays the wallpaper on each screen: whole with bands in the desktop's color («Ajustar»),
// or filling it («Rellenar»), what the frame showed. Read by Windows as the wallpaper is set.
void wallpaperStyle(bool whole) {
  const wchar_t* style = whole ? L"6" : L"10";  // WallpaperStyle's «Ajustar» and «Rellenar»
  RegSetKeyValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle", REG_SZ, style,
                  DWORD((wcslen(style) + 1) * sizeof(wchar_t)));
  RegSetKeyValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"TileWallpaper", REG_SZ, L"0", DWORD(2 * sizeof(wchar_t)));
}

bool setDesktopWallpaper(const std::wstring& file) {
  return SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(file.c_str()),
                               SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
}

// Two names taken in turns, so Windows never reads the one it has as the one it gets.
std::wstring nextWallpaperFile(bool png) {
  CreateDirectoryW(longPath(localDataFolder() + L"\\cache").c_str(), nullptr);
  const std::wstring base = localDataFolder() + L"\\cache\\fondo-de-pantalla-";
  const std::wstring ext = png ? L".png" : L".jpg";
  wchar_t now[MAX_PATH] = {};
  SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, now, 0);
  return base + (std::wstring(now).find(L"fondo-de-pantalla-a") != std::wstring::npos ? L"b" : L"a") + ext;
}

}  // namespace

void setWallpaper(HWND reply, const std::wstring& path) {
  if (gDry) {
    post(reply, L"", say::wallpaperSet());
    return;
  }
  work([reply, path] {
    std::wstring file = plainPath(path);
    const std::wstring ext = extensionOf(file);
    if (!wallpaperable(ext)) {
      post(reply, say::wallpaperFormat(), L"");
      return;
    }
    // Windows takes no WebP as wallpaper: a PNG of it in the cache.
    if (ext == L"webp") {
      const std::wstring png = nextWallpaperFile(true);
      const std::wstring error = exportTo(path, png, 0);
      if (!error.empty()) {
        post(reply, error, L"");
        return;
      }
      file = png;
    }
    wallpaperStyle(true);
    if (setDesktopWallpaper(file)) post(reply, L"", say::wallpaperSet());
    else post(reply, say::wallpaperRefused(), L"");
  });
}

namespace {

// The largest screen's width and height, in pixels.
SIZE largestScreen() {
  SIZE most{1920, 1080};
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM data) -> BOOL {
    MONITORINFO mi{sizeof mi};
    auto* s = reinterpret_cast<SIZE*>(data);
    if (GetMonitorInfoW(m, &mi)) {
      s->cx = std::max(s->cx, mi.rcMonitor.right - mi.rcMonitor.left);
      s->cy = std::max(s->cy, mi.rcMonitor.bottom - mi.rcMonitor.top);
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&most));
  return most;
}

// From the stored pixels to the screen: mirrored (EXIF), then turned clockwise by `quarters`.
struct Turn {
  bool mirror = false;
  int quarters = 0;
};

// The turn of a photo with EXIF orientation `orientation` that the viewer turned `viewerTurn`
// quarters clockwise.
Turn turnOf(int orientation, int viewerTurn) {
  static const int degrees[9] = {0, 0, 0, 180, 180, 270, 90, 90, 270};
  static const bool mirrors[9] = {false, false, true, false, true, true, false, true, false};
  const int at = orientation >= 1 && orientation <= 8 ? orientation : 1;
  return {mirrors[at], ((degrees[at] / 90 + viewerTurn) % 4 + 4) % 4};
}

// A part of the stored photo, in fractions of it.
struct Bounds {
  double left, top, right, bottom;
};

// The part's corners back to the stored photo: turned back, then mirrored back.
Bounds storedBounds(const WallPart& part, Turn turn) {
  auto back = [&](double x, double y) {
    for (int i = 0; i < turn.quarters; i++) {
      const double nx = y, ny = 1 - x;  // a quarter turn counterclockwise
      x = nx, y = ny;
    }
    if (turn.mirror) x = 1 - x;
    return std::pair{x, y};
  };
  const auto [ax, ay] = back(part.x, part.y);
  const auto [bx, by] = back(part.x + part.w, part.y + part.h);
  return {std::clamp(std::min(ax, bx), 0.0, 1.0), std::clamp(std::min(ay, by), 0.0, 1.0),
          std::clamp(std::max(ax, bx), 0.0, 1.0), std::clamp(std::max(ay, by), 0.0, 1.0)};
}

// Pixels cut out of the stored photo, as they are stored.
struct Cut {
  std::vector<uint8_t> bgra;
  UINT w = 0, h = 0;
};

// Mirrored, then turned, pixel by pixel: it is a screen's worth at most.
void mirrorAndTurn(const Cut& cut, Turn turn, Pixels& out) {
  const UINT cw = cut.w, ch = cut.h;
  const bool sideways = turn.quarters % 2 == 1;
  out.w = sideways ? ch : cw;
  out.h = sideways ? cw : ch;
  out.bgra.resize(cut.bgra.size());
  const auto* from = reinterpret_cast<const uint32_t*>(cut.bgra.data());
  auto* to = reinterpret_cast<uint32_t*>(out.bgra.data());
  for (UINT y = 0; y < ch; y++)
    for (UINT x = 0; x < cw; x++) {
      const UINT mx = turn.mirror ? cw - 1 - x : x;
      UINT dx = mx, dy = y;
      switch (turn.quarters) {
        case 1: dx = ch - 1 - y, dy = mx; break;
        case 2: dx = cw - 1 - mx, dy = ch - 1 - y; break;
        case 3: dx = y, dy = cw - 1 - mx; break;
      }
      to[size_t(dy) * out.w + dx] = from[size_t(y) * cw + x];
    }
}

// The part as it shows, read from the file: only the rows and columns it takes, at the size it
// needs (a JPEG is scaled in its decoder), and only then turned upright and as the viewer had it.
bool cutPart(const std::wstring& path, const WallPart& part, SIZE screen, Pixels& out, std::wstring& error) {
  error = say::cannotReadPicture();
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!openFirstFrame(f, path, decoder, frame)) return false;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return false;
  GUID container{};
  decoder->GetContainerFormat(&container);
  const Turn turn = turnOf(exifOrientation(frame.Get(), container), part.turn);
  const Bounds b = storedBounds(part, turn);
  // Its size on the screen, and how much smaller it can be read: as large as the largest screen
  // shows it filled, never larger than it is.
  const double pw = (b.right - b.left) * w, ph = (b.bottom - b.top) * h;
  const bool sideways = turn.quarters % 2 == 1;
  const double shownW = sideways ? ph : pw, shownH = sideways ? pw : ph;
  if (shownW < 1 || shownH < 1) return false;
  const double k = std::min(1.0, std::max(screen.cx / shownW, screen.cy / shownH));
  const UINT sw = std::max(1u, UINT(std::lround(w * k))), sh = std::max(1u, UINT(std::lround(h * k)));
  ComPtr<IWICBitmapSource> source = frame;
  if (sw != w || sh != h) {
    // Half the size or less: a JPEG comes smaller from its decoder first, much faster.
    if (sw * 2 <= w && sh * 2 <= h)
      if (auto lesser = reduced(f, frame, w, h, sw, sh)) source = lesser;
    source = scaled(f, source, sw, sh);
    if (!source) return false;
  }
  source = toDisplay(frame.Get(), source.Get(), GUID_WICPixelFormat32bppBGRA);
  if (!source) return false;
  const INT x0 = INT(std::floor(b.left * sw)), y0 = INT(std::floor(b.top * sh));
  const INT x1 = std::max(x0 + 1, std::min(INT(sw), INT(std::ceil(b.right * sw - 1e-6))));
  const INT y1 = std::max(y0 + 1, std::min(INT(sh), INT(std::ceil(b.bottom * sh - 1e-6))));
  const WICRect rect{x0, y0, x1 - x0, y1 - y0};
  if (uint64_t(rect.Width) * rect.Height * 4 > kDecodeLimit) {
    error = say::tooLargeForThis();
    return false;
  }
  Cut cut{std::vector<uint8_t>(size_t(rect.Width) * rect.Height * 4), UINT(rect.Width), UINT(rect.Height)};
  if (FAILED(source->CopyPixels(&rect, UINT(rect.Width) * 4, UINT(cut.bgra.size()), cut.bgra.data()))) return false;
  mirrorAndTurn(cut, turn, out);
  out.opaque = allOpaque(out.bgra);
  error.clear();
  return true;
}

}  // namespace

void setWallpaperPart(HWND reply, const std::wstring& path, WallPart part, bool whole) {
  wchar_t testTo[MAX_PATH] = {};
  const bool test = gDry && GetEnvironmentVariableW(L"CHRONO2_WALLPAPER_TO", testTo, MAX_PATH) > 0;
  if (gDry && !test) {
    post(reply, L"", say::wallpaperSet());
    return;
  }
  const std::wstring dest = testTo;
  work([reply, path, part, whole, test, dest] {
    if (!wallpaperable(extensionOf(path))) {
      post(reply, say::wallpaperFormat(), L"");
      return;
    }
    const auto started = std::chrono::steady_clock::now();
    Pixels px;
    std::wstring error;
    if (!cutPart(path, part, largestScreen(), px, error)) {
      post(reply, error, L"");
      return;
    }
    // JPEG for a photo (small, and quick for Windows to read), PNG when something shows through.
    // (a test writes what its file's name says)
    const bool png = test ? extensionOf(dest) == L"png" : !px.opaque;
    std::vector<uint8_t> bytes;
    if (!encode(px, png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, bytes)) {
      post(reply, say::cannotPrepareWallpaper(), L"");
      return;
    }
    const std::wstring file = test ? dest : nextWallpaperFile(png);
    if (!writeFile(file, bytes)) {
      post(reply, say::with(say::cannotPrepareWallpaperFor, winError(GetLastError())), L"");
      return;
    }
    logLine("fondo de pantalla: %ux%u en %lld ms", px.w, px.h,
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
    if (!test) wallpaperStyle(whole);
    if (test || setDesktopWallpaper(file)) post(reply, L"", say::wallpaperSet());
    else post(reply, say::wallpaperRefused(), L"");
  });
}

bool imageSize(const std::wstring& path, UINT& width, UINT& height, std::wstring& error) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!openFirstFrame(f, path, decoder, frame) || FAILED(frame->GetSize(&width, &height))) {
    error = say::cannotReadPicture();
    return false;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  if (exifOrientation(frame.Get(), container) >= 5) std::swap(width, height);
  return true;
}

}  // namespace actions
