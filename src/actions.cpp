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
#include <chrono>
#include <thread>

namespace actions {
namespace {

constexpr uint64_t kLimit = 512ull << 20;  // media::DECODE_LIMIT

void post(HWND reply, std::wstring error, std::wstring done) {
  auto* d = new ActionDone{std::move(error), std::move(done)};
  if (!PostMessageW(reply, WM_APP_ACTION, 0, reinterpret_cast<LPARAM>(d))) delete d;
}

// A worker with COM, as WIC needs.
template <class F>
void work(F f) {
  std::thread([f] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    f();
    releaseWic();
    CoUninitialize();
  }).detach();
}

// The photo's first frame, upright and in straight BGRA, `width` wide (0: its own size).
struct Pixels {
  UINT w = 0, h = 0;
  std::vector<uint8_t> bgra;  // rows of w * 4 bytes
  bool opaque = true;
};
bool readPixels(const std::wstring& path, UINT width, Pixels& out, std::wstring& error) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame))) {
    error = L"No se pudo leer la imagen.";
    return false;
  }
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) {
    error = L"No se pudo leer la imagen.";
    return false;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  const int orientation = exifOrientation(frame.Get(), container);
  // A giant photo is never held whole: it can only be made smaller, read a few rows at a time and
  // made upright after that.
  const bool giant = uint64_t(w) * h * 4 > kLimit;
  const bool sideways = orientation >= 5;
  const UINT upW = sideways ? h : w, upH = sideways ? w : h;
  const UINT smallH = width ? std::max<UINT>(1, UINT(std::lround(double(upH) * width / upW))) : 0;
  if (giant && (!width || width >= upW || uint64_t(width) * smallH * 4 > kLimit)) {
    error = L"La imagen es demasiado grande para esto. Podés hacer una copia más chica con «Cambiar tamaño».";
    return false;
  }
  ComPtr<IWICFormatConverter> conv;
  f->CreateFormatConverter(&conv);
  if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom))) {
    error = L"No se pudo leer la imagen.";
    return false;
  }
  ComPtr<IWICBitmapSource> source = conv;
  if (giant) {
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(source.Get(), sideways ? smallH : width, sideways ? width : smallH,
                                  WICBitmapInterpolationModeHighQualityCubic))) {
      error = L"No se pudo cambiar el tamaño de la imagen.";
      return false;
    }
    source = scaler;
    width = 0;  // done
  }
  static const WICBitmapTransformOptions turns[9] = {
      WICBitmapTransformRotate0, WICBitmapTransformRotate0, WICBitmapTransformFlipHorizontal,
      WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
      WICBitmapTransformOptions(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate90,
      WICBitmapTransformOptions(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
      WICBitmapTransformRotate270};
  if (orientation > 1) {
    ComPtr<IWICBitmap> held;
    ComPtr<IWICBitmapFlipRotator> turn;
    if (SUCCEEDED(f->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &held)) &&
        SUCCEEDED(f->CreateBitmapFlipRotator(&turn)) && SUCCEEDED(turn->Initialize(held.Get(), turns[orientation])))
      source = turn;
  }
  source->GetSize(&w, &h);
  if (width && width != w) {
    const UINT th = std::max<UINT>(1, UINT(std::lround(double(h) * width / w)));
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(source.Get(), width, th, WICBitmapInterpolationModeHighQualityCubic))) {
      error = L"No se pudo cambiar el tamaño de la imagen.";
      return false;
    }
    source = scaler;
    w = width;
    h = th;
  }
  out.w = w;
  out.h = h;
  out.bgra.resize(size_t(w) * h * 4);
  if (FAILED(source->CopyPixels(nullptr, w * 4, UINT(out.bgra.size()), out.bgra.data()))) {
    error = L"No se pudo leer la imagen.";
    return false;
  }
  for (size_t i = 3; i < out.bgra.size() && out.opaque; i += 4) out.opaque = out.bgra[i] == 255;
  return true;
}

// The pixels as a file of `container`'s format, in memory.
bool encode(const Pixels& px, const GUID& container, std::vector<uint8_t>& bytes) {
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
  if (jpeg) {
    // JPEG has no transparency, and a lower quality leaves visible blocks (Chrono 1: 92).
    PROPBAG2 opt{};
    opt.pstrName = const_cast<wchar_t*>(L"ImageQuality");
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_R4;
    v.fltVal = 0.92f;
    props->Write(1, &opt, &v);
  } else if (bmp && !px.opaque) {
    PROPBAG2 opt{};
    opt.pstrName = const_cast<wchar_t*>(L"EnableV5Header32bppBGRA");
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = VARIANT_TRUE;
    props->Write(1, &opt, &v);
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
                                palette ? WICBitmapPaletteTypeCustom : WICBitmapPaletteTypeCustom)))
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

bool writeFile(const std::wstring& path, const std::vector<uint8_t>& bytes) {
  HANDLE h = CreateFileW(longPath(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(h, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size() &&
                  FlushFileBuffers(h);
  CloseHandle(h);
  return ok;
}

// media::export: a copy of the photo at `dest` (never over the photo itself), re-encoded in the
// destination's format or at another width when needed, written aside and moved into place.
}  // namespace

std::wstring exportTo(const std::wstring& path, const std::wstring& dest, UINT width) {
  if (sameOnDisk(path, dest)) return L"Elegí otro nombre: Chrono no reemplaza la foto original.";
  // Nor the original the editor keeps of it.
  if (sameOnDisk(edit::backupOf(path), dest)) return L"Elegí otro nombre: ahí está la original que guarda Chrono.";
  const std::wstring from = extensionOf(path), to = extensionOf(dest);
  const std::wstring temp = dest + L".chrono-tmp";
  std::wstring error;
  bool written = false;
  if (!width && (to == from || (jpegExt(to) && jpegExt(from)))) {
    if (!CopyFileW(longPath(path).c_str(), longPath(temp).c_str(), FALSE)) error = winError(GetLastError());
    else written = true;
  } else {
    GUID container{};
    const bool webp = to == L"webp";
    if (jpegExt(to)) container = GUID_ContainerFormatJpeg;
    else if (to == L"png") container = GUID_ContainerFormatPng;
    else if (to == L"bmp") container = GUID_ContainerFormatBmp;
    else if (to == L"tif" || to == L"tiff") container = GUID_ContainerFormatTiff;
    else if (to == L"gif") container = GUID_ContainerFormatGif;
    else if (!webp) return L"Elegí JPG, PNG, WebP, BMP o TIFF.";
    if (!decodable(from)) return L"Esta imagen solo se puede guardar como copia, en su mismo formato.";
    Pixels px;
    if (!readPixels(path, width, px, error)) return error;
    std::vector<uint8_t> bytes;
    if (webp ? !encodeWebpLossless(px.bgra.data(), px.w, px.h, px.w * 4, bytes) : !encode(px, container, bytes))
      error = L"no se pudo convertir";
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
    return L"No se pudo guardar la imagen: " + error;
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
  return L"Windows no pudo hacerlo con esta imagen.";
}

}  // namespace

bool gDry = false;

namespace {
HWND gHolder = nullptr;  // who holds the mouse in a hidden test
}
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
bool intrudes(HWND hwnd) { return hwnd && (GetForegroundWindow() == hwnd || GetCapture() == hwnd || IsWindowVisible(hwnd)); }

bool decodable(const std::wstring& ext) {
  static const wchar_t* list[] = {L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"gif", L"bmp", L"tif", L"tiff"};
  for (auto* e : list)
    if (ext == e) return true;
  return false;
}

bool wallpaperable(const std::wstring& ext) { return ext != L"svg" && ext != L"avif"; }

namespace {

// Puts the pixels on the clipboard (on a worker).
void copyPixels(HWND reply, const Pixels& px, const std::wstring& copied, const std::wstring& failed) {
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
  const size_t pixels = px.bgra.size();
  HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + pixels);
  HGLOBAL pngMem = GlobalAlloc(GMEM_MOVEABLE, png.size());
  bool ok = dib && pngMem;
  if (ok) {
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
    memcpy(GlobalLock(pngMem), png.data(), png.size());
    GlobalUnlock(pngMem);
  }
  // The clipboard may be busy with another program for a moment.
  bool opened = false;
  for (int i = 0; ok && i < 20 && !(opened = OpenClipboard(nullptr) != FALSE); i++) Sleep(25);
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

}  // namespace

void copyImage(HWND reply, const std::wstring& path) {
  if (gDry) {
    work([reply] {
      Sleep(600);
      post(reply, L"", L"Imagen copiada.");
    });
    return;
  }
  work([=] {
    Pixels px;
    std::wstring error;
    const std::wstring failed = L"No se pudo copiar la imagen.";
    if (readPixels(path, 0, px, error)) copyPixels(reply, px, L"Imagen copiada.", failed);
    else post(reply, failed, L"");
  });
}

void copyFrame(HWND reply, std::unique_ptr<Frame> frame) {
  auto px = std::make_shared<Pixels>(Pixels{frame->width, frame->height, std::move(frame->bgra)});
  work([=] { copyPixels(reply, *px, L"Fotograma copiado.", L"No se pudo copiar el fotograma."); });
}

void saveFrame(HWND owner, const std::wstring& video, double at, std::unique_ptr<Frame> frame) {
  std::wstring dest;
  if (gDry) {  // the hidden tests show no dialog
    wchar_t to[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"CHRONO2_SAVE_FRAME", to, MAX_PATH);
    dest = to;
  } else {
    const std::wstring source = plainPath(video);
    std::wstring stem = nameOf(source);
    if (const size_t dot = stem.rfind(L'.'); dot != std::wstring::npos) stem.resize(dot);
    const int second = int(at);
    wchar_t moment[32];
    swprintf_s(moment, L" %dm%02ds.png", second / 60, second % 60);
    ComPtr<IFileSaveDialog> dialog;
    ComPtr<IShellItem> folder, item;
    const COMDLG_FILTERSPEC types[] = {{L"PNG", L"*.png"}};
    wchar_t* chosen = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
      dialog->SetTitle(L"Guardar fotograma");
      dialog->SetFileName((stem + moment).c_str());
      dialog->SetFileTypes(1, types);
      dialog->SetDefaultExtension(L"png");
      if (SUCCEEDED(SHCreateItemFromParsingName(folderOf(source).c_str(), nullptr, IID_PPV_ARGS(&folder))))
        dialog->SetFolder(folder.Get());
      if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&item)) &&
          SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) {
        dest = chosen;
        CoTaskMemFree(chosen);
      }
    } else {
      post(owner, L"No se pudo abrir el diálogo para guardar.", L"");
    }
  }
  if (dest.empty()) return;
  auto px = std::make_shared<Pixels>(Pixels{frame->width, frame->height, std::move(frame->bgra)});
  work([=] {
    std::wstring error;
    std::vector<uint8_t> png;
    if (sameOnDisk(video, dest)) {
      error = L"Elegí otro nombre: Chrono no reemplaza el video.";
    } else if (!encode(*px, GUID_ContainerFormatPng, png)) {
      error = L"No se pudo leer el fotograma.";
    } else {
      // Written aside, then put in place.
      const std::wstring temp = dest + L".chrono-tmp";
      if (!writeFile(temp, png) ||
          !MoveFileExW(longPath(temp).c_str(), longPath(dest).c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = L"No se pudo guardar el fotograma: " + winError(GetLastError());
        DeleteFileW(longPath(temp).c_str());
      }
    }
    post(owner, error, error.empty() ? L"Fotograma guardado." : L"");
  });
}


// The files as Explorer hands them over (the shell's own data object: the list of files, their
// shell ids and the rest it offers), so every program that takes files from Explorer takes these.
static ComPtr<IDataObject> dataFor(const std::vector<std::wstring>& paths) {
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

// The picture that follows the mouse (premultiplied BGRA), and where in it the mouse is.
struct DragPicture {
  UINT w = 0, h = 0;
  std::vector<uint8_t> pixels;
  POINT hot{};
};

// The thumbnail, 160 px at most either way, with the card's rounded corners, a light rim and a soft
// shadow; several files show a second card behind it and how many they are, in the accent.
static bool drawDragPicture(UINT w, UINT h, const std::vector<uint8_t>& pixels, size_t count, float scale,
                            D2D1_COLOR_F accent, D2D1_COLOR_F onAccent, DragPicture& out) {
  const bool photo = w && h && pixels.size() >= size_t(w) * h * 4;
  float tw = 132, th = 96;
  if (photo) {
    const float k = 160.f / float(std::max(w, h));
    tw = std::max(56.f, w * k);
    th = std::max(56.f, h * k);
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
  ComPtr<ID2D1SolidColorBrush> brush;
  dc->CreateSolidColorBrush(D2D1::ColorF(0, 0), &brush);
  const auto fill = [&](const D2D1_RECT_F& r, float radius, D2D1_COLOR_F color) {
    brush->SetColor(color);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush.Get());
  };
  const auto card = [&](const D2D1_RECT_F& r) {
    // (A shadow of a few soft steps: this is drawn once, in memory.)
    for (int i = 6; i >= 1; i--)
      fill(D2D1::RectF(r.left - i, r.top - i + 3, r.right + i, r.bottom + i + 3), 10.f + i, rgba(0, 0, 0, .045f));
  };
  dc->BeginDraw();
  dc->Clear(D2D1::ColorF(0, 0));
  dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
  const D2D1_RECT_F r = D2D1::RectF(pad, pad, pad + tw, pad + th);
  if (count > 1) {
    const D2D1_RECT_F behind = D2D1::RectF(r.left + 7, r.top + 7, r.right + 7, r.bottom + 7);
    card(behind);
    fill(behind, 10, rgba(236, 242, 247));
    brush->SetColor(rgba(255, 255, 255, .9f));
    dc->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(behind.left + .75f, behind.top + .75f, behind.right - .75f, behind.bottom - .75f), 9.25f, 9.25f),
        brush.Get(), 1.5f);
  }
  card(r);
  ComPtr<ID2D1Bitmap> thumb;
  if (photo && SUCCEEDED(dc->CreateBitmap(
                   D2D1::SizeU(w, h), pixels.data(), w * 4,
                   D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &thumb))) {
    // It covers its box, as a card's photo does.
    const float k = std::max(tw / w, th / h);
    ComPtr<ID2D1BitmapBrush1> picture;
    dc->CreateBitmapBrush(
        thumb.Get(),
        D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC),
        D2D1::BrushProperties(1, D2D1::Matrix3x2F::Scale(k, k) *
                                     D2D1::Matrix3x2F::Translation(r.left + (tw - w * k) / 2, r.top + (th - h * k) / 2)),
        &picture);
    fill(r, 10, rgba(255, 255, 255));
    if (picture) dc->FillRoundedRectangle(D2D1::RoundedRect(r, 10, 10), picture.Get());
  } else {
    fill(r, 10, rgba(236, 242, 247));
  }
  brush->SetColor(rgba(255, 255, 255, .9f));
  dc->DrawRoundedRectangle(
      D2D1::RoundedRect(D2D1::RectF(r.left + .75f, r.top + .75f, r.right - .75f, r.bottom - .75f), 9.25f, 9.25f), brush.Get(), 1.5f);
  if (count > 1) {
    const std::wstring text = count > 99 ? L"99+" : std::to_wstring(count);
    const float bh = 24, bw = std::max(bh, 14.f + 7.5f * text.size());
    const D2D1_RECT_F b = D2D1::RectF(r.right - bw + 9, r.top - 9, r.right + 9, r.top - 9 + bh);
    for (int i = 3; i >= 1; i--)
      fill(D2D1::RectF(b.left - i, b.top - i + 2, b.right + i, b.bottom + i + 2), bh / 2 + i, rgba(0, 0, 0, .07f));
    fill(b, bh / 2, accent);
    brush->SetColor(rgba(255, 255, 255, .9f));
    dc->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(b.left + .75f, b.top + .75f, b.right - .75f, b.bottom - .75f), bh / 2 - .75f, bh / 2 - .75f),
        brush.Get(), 1.5f);
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> format;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))) &&
        SUCCEEDED(dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                           DWRITE_FONT_STRETCH_NORMAL, 13, L"es-AR", &format))) {
      format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
      format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      brush->SetColor(onAccent);
      dc->DrawText(text.c_str(), UINT32(text.size()), format.Get(), D2D1::RectF(b.left, b.top - 1, b.right, b.bottom - 1), brush.Get());
    }
  }
  if (FAILED(dc->EndDraw())) return false;
  out.pixels.resize(size_t(out.w) * out.h * 4);
  return SUCCEEDED(bitmap->CopyPixels(nullptr, out.w * 4, UINT(out.pixels.size()), out.pixels.data()));
}

// A window of its own for the picture, over everything and through which the mouse passes, so
// whatever is under it still gets the files.
static HWND showDragPicture(const DragPicture& p) {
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

bool dragOut(HWND hwnd, const std::vector<std::wstring>& paths, UINT w, UINT h, const std::vector<uint8_t>& pixels,
             D2D1_COLOR_F accent, D2D1_COLOR_F onAccent) {
  logLine("drag: %zu files out, the first %s", paths.size(), paths.empty() ? "" : narrow(paths[0]).c_str());
  if (gDry || paths.empty()) return false;
  ComPtr<IDataObject> data = dataFor(paths);
  if (!data) return false;
  DragPicture picture;
  HWND shown = nullptr;
  if (drawDragPicture(w, h, pixels, paths.size(), GetDpiForWindow(hwnd) / 96.f, accent, onAccent, picture))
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
  if (!drawDragPicture(px.w, px.h, pre, count, scale, accent, onAccent, picture)) return 1;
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
  if (!OpenClipboard(owner)) return L"No se pudo copiar la ruta.";
  EmptyClipboard();
  bool ok = false;
  if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t))) {
    memcpy(GlobalLock(mem), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    if (!ok) GlobalFree(mem);
  }
  CloseClipboard();
  return ok ? L"" : L"No se pudo copiar la ruta.";
}

// Windows' dialog for a copy of the photo, named after it and in its folder, in `ext`'s format first and
// then the rest Chrono can write. False when it was closed, or with `error` when it never came.
static bool pickDest(HWND owner, const std::wstring& path, const wchar_t* title, const std::wstring& suffix,
                     const std::wstring& ext, std::wstring& dest, std::wstring& error) {
  const std::wstring source = plainPath(path);
  std::wstring stem = nameOf(source);
  if (const size_t dot = stem.rfind(L'.'); dot != std::wstring::npos) stem.resize(dot);
  ComPtr<IFileSaveDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
    error = L"No se pudo abrir el diálogo para guardar.";
    return false;
  }
  dialog->SetTitle(title);
  dialog->SetFileName((stem + suffix + ext).c_str());
  ComPtr<IShellItem> folder;
  if (SUCCEEDED(SHCreateItemFromParsingName(folderOf(source).c_str(), nullptr, IID_PPV_ARGS(&folder))))
    dialog->SetFolder(folder.Get());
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
  if (FAILED(dialog->Show(owner))) return false;
  ComPtr<IShellItem> item;
  wchar_t* chosen = nullptr;
  if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return false;
  dest = chosen;
  CoTaskMemFree(chosen);
  return true;
}

bool saveAs(HWND owner, const std::wstring& path, UINT width) {
  if (gDry) {
    post(owner, L"", L"Imagen guardada.");
    return true;
  }
  const std::wstring ext = extensionOf(plainPath(path));
  std::wstring dest, error;
  if (!pickDest(owner, path, width ? L"Guardar imagen con otro tamaño" : L"Guardar como",
                width ? L" (" + std::to_wstring(width) + L" px)." : L" (copia).", ext, dest, error)) {
    if (!error.empty()) post(owner, error, L"");
    return false;
  }
  work([owner, path, dest, width] {
    const std::wstring error = exportTo(path, dest, width);
    post(owner, error, error.empty() ? L"Imagen guardada." : L"");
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
  return pickDest(owner, photo, L"Guardar copia", L" (editada).", edit::writable(ext) ? ext : L"jpg", dest, error);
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
  return L"Windows no pudo abrir sus aplicaciones predeterminadas.";
}

namespace {

// How Windows lays the wallpaper on each screen: whole with bands in the desktop's color («Ajustar»),
// or filling it («Rellenar»), what the frame showed. Read by Windows as the wallpaper is set.
void wallpaperStyle(bool whole) {
  const wchar_t* style = whole ? L"6" : L"10";
  RegSetKeyValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallpaperStyle", REG_SZ, style,
                  DWORD((wcslen(style) + 1) * sizeof(wchar_t)));
  RegSetKeyValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"TileWallpaper", REG_SZ, L"0", DWORD(2 * sizeof(wchar_t)));
}

}  // namespace

void setWallpaper(HWND reply, const std::wstring& path) {
  if (gDry) {
    post(reply, L"", L"Listo, ya es tu fondo de pantalla.");
    return;
  }
  work([reply, path] {
    std::wstring file = plainPath(path);
    const std::wstring ext = extensionOf(file);
    if (!wallpaperable(ext)) {
      post(reply, L"Windows no puede usar este formato como fondo.", L"");
      return;
    }
    // Windows takes no WebP as wallpaper: a PNG of it in the cache.
    if (ext == L"webp") {
      const std::wstring png = dataFolder(false) + L"\\cache\\fondo-de-pantalla.png";
      const std::wstring error = exportTo(path, png, 0);
      if (!error.empty()) {
        post(reply, error, L"");
        return;
      }
      file = png;
    }
    wallpaperStyle(true);
    if (SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(file.c_str()),
                              SPIF_UPDATEINIFILE | SPIF_SENDCHANGE))
      post(reply, L"", L"Listo, ya es tu fondo de pantalla.");
    else
      post(reply, L"Windows no aceptó esta imagen como fondo de pantalla.", L"");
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

// The part as it shows, read from the file: only the rows and columns it takes, at the size it
// needs (a JPEG is scaled in its decoder), and only then turned upright and as the viewer had it.
bool cutPart(const std::wstring& path, const WallPart& part, SIZE screen, Pixels& out, std::wstring& error) {
  error = L"No se pudo leer la imagen.";
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)))
    return false;
  UINT w = 0, h = 0;
  frame->GetSize(&w, &h);
  if (!w || !h) return false;
  GUID container{};
  decoder->GetContainerFormat(&container);
  // From the stored pixels to the screen: mirrored (EXIF), then turned clockwise by `quarters`.
  static const int degrees[9] = {0, 0, 0, 180, 180, 270, 90, 90, 270};
  static const bool mirrors[9] = {false, false, true, false, true, true, false, true, false};
  const int o = exifOrientation(frame.Get(), container);
  const int at = o >= 1 && o <= 8 ? o : 1;
  const bool mirror = mirrors[at];
  const int quarters = ((degrees[at] / 90 + part.turn) % 4 + 4) % 4;
  // The part's corners back to the stored photo, in fractions: turned back, then mirrored back.
  auto back = [&](double x, double y) {
    for (int i = 0; i < quarters; i++) {
      const double nx = y, ny = 1 - x;  // a quarter turn counterclockwise
      x = nx, y = ny;
    }
    if (mirror) x = 1 - x;
    return std::pair{x, y};
  };
  const auto [ax, ay] = back(part.x, part.y);
  const auto [bx, by] = back(part.x + part.w, part.y + part.h);
  const double left = std::clamp(std::min(ax, bx), 0.0, 1.0), right = std::clamp(std::max(ax, bx), 0.0, 1.0);
  const double top = std::clamp(std::min(ay, by), 0.0, 1.0), bottom = std::clamp(std::max(ay, by), 0.0, 1.0);
  // Its size on the screen, and how much smaller it can be read: as large as the largest screen
  // shows it filled, never larger than it is.
  const double pw = (right - left) * w, ph = (bottom - top) * h;
  const bool sideways = quarters % 2 == 1;
  const double shownW = sideways ? ph : pw, shownH = sideways ? pw : ph;
  if (shownW < 1 || shownH < 1) return false;
  const double k = std::min(1.0, std::max(screen.cx / shownW, screen.cy / shownH));
  const UINT sw = std::max(1u, UINT(std::lround(w * k))), sh = std::max(1u, UINT(std::lround(h * k)));
  ComPtr<IWICBitmapSource> source = frame;
  if (sw != w || sh != h) {
    // Half the size or less: a JPEG comes smaller from its decoder first, much faster.
    if (sw * 2 <= w && sh * 2 <= h)
      if (auto lesser = reduced(f, frame, w, h, sw, sh)) source = lesser;
    ComPtr<IWICBitmapScaler> scaler;
    f->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(source.Get(), sw, sh, WICBitmapInterpolationModeHighQualityCubic))) return false;
    source = scaler;
  }
  ComPtr<IWICFormatConverter> conv;
  f->CreateFormatConverter(&conv);
  if (FAILED(conv->Initialize(source.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeCustom)))
    return false;
  const INT x0 = INT(std::floor(left * sw)), y0 = INT(std::floor(top * sh));
  const INT x1 = std::max(x0 + 1, std::min(INT(sw), INT(std::ceil(right * sw - 1e-6))));
  const INT y1 = std::max(y0 + 1, std::min(INT(sh), INT(std::ceil(bottom * sh - 1e-6))));
  const WICRect rect{x0, y0, x1 - x0, y1 - y0};
  if (uint64_t(rect.Width) * rect.Height * 4 > kLimit) {
    error = L"La imagen es demasiado grande para esto.";
    return false;
  }
  std::vector<uint8_t> cut(size_t(rect.Width) * rect.Height * 4);
  if (FAILED(conv->CopyPixels(&rect, UINT(rect.Width) * 4, UINT(cut.size()), cut.data()))) return false;
  // Mirrored, then turned, pixel by pixel: it is a screen's worth at most.
  const UINT cw = UINT(rect.Width), ch = UINT(rect.Height);
  out.w = sideways ? ch : cw;
  out.h = sideways ? cw : ch;
  out.bgra.resize(cut.size());
  const auto* from = reinterpret_cast<const uint32_t*>(cut.data());
  auto* to = reinterpret_cast<uint32_t*>(out.bgra.data());
  for (UINT y = 0; y < ch; y++)
    for (UINT x = 0; x < cw; x++) {
      const UINT mx = mirror ? cw - 1 - x : x;
      UINT dx = mx, dy = y;
      switch (quarters) {
        case 1: dx = ch - 1 - y, dy = mx; break;
        case 2: dx = cw - 1 - mx, dy = ch - 1 - y; break;
        case 3: dx = y, dy = cw - 1 - mx; break;
      }
      to[size_t(dy) * out.w + dx] = from[size_t(y) * cw + x];
    }
  out.opaque = true;
  for (size_t i = 3; i < out.bgra.size() && out.opaque; i += 4) out.opaque = out.bgra[i] == 255;
  error.clear();
  return true;
}

}  // namespace

void setWallpaperPart(HWND reply, const std::wstring& path, WallPart part, bool whole) {
  wchar_t testTo[MAX_PATH] = {};
  const bool test = gDry && GetEnvironmentVariableW(L"CHRONO2_WALLPAPER_TO", testTo, MAX_PATH) > 0;
  if (gDry && !test) {
    post(reply, L"", L"Listo, ya es tu fondo de pantalla.");
    return;
  }
  const std::wstring dest = testTo;
  work([reply, path, part, whole, test, dest] {
    if (!wallpaperable(extensionOf(path))) {
      post(reply, L"Windows no puede usar este formato como fondo.", L"");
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
      post(reply, L"No se pudo preparar el fondo de pantalla.", L"");
      return;
    }
    // Two names taken in turns, so Windows never reads the one it has as the one it gets.
    std::wstring file = dest;
    if (!test) {
      CreateDirectoryW(longPath(dataFolder(false) + L"\\cache").c_str(), nullptr);
      const std::wstring base = dataFolder(false) + L"\\cache\\fondo-de-pantalla-";
      const std::wstring ext = png ? L".png" : L".jpg";
      wchar_t now[MAX_PATH] = {};
      SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, now, 0);
      file = base + (std::wstring(now).find(L"fondo-de-pantalla-a") != std::wstring::npos ? L"b" : L"a") + ext;
    }
    if (!writeFile(file, bytes)) {
      post(reply, L"No se pudo preparar el fondo de pantalla: " + winError(GetLastError()), L"");
      return;
    }
    logLine("fondo de pantalla: %ux%u en %lld ms", px.w, px.h,
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
    if (!test) wallpaperStyle(whole);
    if (test || SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(file.c_str()),
                                      SPIF_UPDATEINIFILE | SPIF_SENDCHANGE))
      post(reply, L"", L"Listo, ya es tu fondo de pantalla.");
    else
      post(reply, L"Windows no aceptó esta imagen como fondo de pantalla.", L"");
  });
}

bool imageSize(const std::wstring& path, UINT& width, UINT& height, std::wstring& error) {
  IWICImagingFactory* f = wicFactory();
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (!f || FAILED(f->CreateDecoderFromFilename(longPath(path).c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height))) {
    error = L"No se pudo leer la imagen.";
    return false;
  }
  GUID container{};
  decoder->GetContainerFormat(&container);
  if (exifOrientation(frame.Get(), container) >= 5) std::swap(width, height);
  return true;
}

}  // namespace actions
