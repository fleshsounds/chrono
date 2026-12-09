// Checks the editor without a window (not part of Chrono):
//   edit-check test <folder>                      its arithmetic and the files it writes, in an empty folder
//   edit-check render <photo> <edit.json> <out.png> [scale]
//                                                 the edit drawn at full size, or at a screen's scale
//   edit-check auto <photo>                       what "Automático" picks
//   edit-check save <photo> <edit.json>           "Guardar", and then
//   edit-check restore <photo>                    "Volver a la original"
//   edit-check copy <photo> <edit.json> <dest>    "Guardar copia"
// An edit is Chrono 1's JSON (src/lib/edit.ts). Renders are straight BGRA PNGs.
#include "edit_files.h"
#include "edit_render.h"
#include "json.h"

#include <cstdio>
#include <fstream>
#include <thread>

using namespace edit;

namespace {

int gFailed = 0, gChecked = 0;
#define CHECK(what)                                              \
  do {                                                           \
    gChecked++;                                                  \
    if (!(what)) gFailed++, printf("line %d: %s\n", __LINE__, #what); \
  } while (0)

bool close(double a, double b, double by = 1e-6) { return std::fabs(a - b) < by; }
bool close(std::pair<double, double> a, double x, double y) { return close(a.first, x) && close(a.second, y); }

// --- The arithmetic, as src/lib/edit.test.ts checks Chrono 1's -----------------------------------

void arithmetic() {
  const double W = 400, H = 300;
  Edit e;
  CHECK(outputSize(e, W, H).w == W && outputSize(e, W, H).h == H);
  CHECK(close(sourceMap(e, W, H)(123.5, 45.5), 123.5, 45.5));
  e.turn = 1;  // turned right, the photo's bottom left is the new top left
  CHECK(outputSize(e, W, H).w == H && outputSize(e, W, H).h == W);
  CHECK(close(sourceMap(e, W, H)(0, 0), 0, H) && close(sourceMap(e, W, H)(H, 0), 0, 0));
  e.turn = 2;
  CHECK(close(sourceMap(e, W, H)(0, 0), W, H));
  e.turn = 3;
  CHECK(close(sourceMap(e, W, H)(0, 0), W, 0));
  e = {};
  e.crop = {0.25, 0.5, 0.5, 0.25};
  CHECK(outputSize(e, W, H).w == 200 && outputSize(e, W, H).h == 75);
  CHECK(close(sourceMap(e, W, H)(0, 0), 100, 150) && close(sourceMap(e, W, H)(200, 75), 300, 225));
  for (const double degrees : {-45., -10., 3., 30., 45.}) {
    e = {};
    e.straighten = degrees;
    const Affine map = sourceMap(e, W, H);
    CHECK(close(map(W / 2, H / 2), W / 2, H / 2));
    for (const double x : {0., W})
      for (const double y : {0., H}) {
        const auto [sx, sy] = map(x, y);
        CHECK(sx >= -1e-6 && sx <= W + 1e-6 && sy >= -1e-6 && sy <= H + 1e-6);
      }
  }
  CHECK(straightenScale(W, H, 0) == 1 && straightenScale(W, H, 10) > 1);
  e.straighten = 10;
  CHECK(sourceMap(e, W, H)(W / 2, 0).first < W / 2);
  e = {};
  e.crop = {0.1, 0.2, 0.3, 0.4};
  const Edit once = turnEdit(e, 1);
  auto middle = [&](const Edit& x) {
    const Size out = outputSize(x, W, H);
    return sourceMap(x, W, H)(out.w / 2, out.h / 2);
  };
  CHECK(once.turn == 1 && once.crop == (Crop{1 - 0.2 - 0.4, 0.1, 0.4, 0.3}));
  CHECK(close(middle(once), middle(e).first, middle(e).second));
  Edit back = e;
  for (int i = 0; i < 4; i++) back = turnEdit(back, 1);
  CHECK(back.turn == 0 && close(back.crop.x, 0.1) && close(back.crop.y, 0.2) && close(back.crop.w, 0.3));
  CHECK(close(turnEdit(turnEdit(e, 1), -1).crop.x, e.crop.x));

  const Crop whole;
  const Crop square = shapeCrop(whole, Ratio::Square, W, H);
  CHECK(close(square.w * W, square.h * H) && close(square.h, 1) && close(square.x, (1 - square.w) / 2));
  const Crop wide = shapeCrop(whole, Ratio::Wide, W, H), tall = shapeCrop(whole, Ratio::FourThree, H, W);
  CHECK(close(wide.w * W / (wide.h * H), 16.0 / 9) && close(tall.w * H / (tall.h * W), 3.0 / 4));
  CHECK(shapeCrop(whole, Ratio::Free, W, H) == whole);
  const Crop wider = shapeCrop(square, Ratio::Wide, W, H), four = shapeCrop(wider, Ratio::FourThree, W, H);
  CHECK(close(wider.w, 1) && four == whole);
  const Crop corner = shapeCrop({0.7, 0.1, 0.3, 0.3}, Ratio::Square, W, H);
  CHECK(close(corner.x + corner.w, 1) && close(corner.y, 0) && shapeCrop(corner, Ratio::Free, W, H) == corner);
  const Crop start{0.2, 0.2, 0.5, 0.5};
  CHECK(dragCrop(start, Move, 0.5, -0.5, Ratio::Free, W, H) == (Crop{0.5, 0, 0.5, 0.5}));
  const Crop freely = dragCrop(start, South | East, 0.1, 0.2, Ratio::Free, W, H);
  CHECK(close(freely.x, 0.2) && close(freely.y, 0.2) && close(freely.w, 0.6) && close(freely.h, 0.7));
  for (const int handle : {1, 2, 4, 8, 1 | 4, 1 | 8, 2 | 4, 2 | 8}) {
    const Crop c = dragCrop(shapeCrop(start, Ratio::FourThree, W, H), handle, 0.4, -0.3, Ratio::FourThree, W, H);
    CHECK(close(c.w * W / (c.h * H), 4.0 / 3) && c.x >= -1e-9 && c.y >= -1e-9 && c.x + c.w <= 1 + 1e-9 &&
          c.y + c.h <= 1 + 1e-9);
  }
  const Crop shaped = shapeCrop(start, Ratio::Wide, W, H);
  CHECK(close(dragCrop(shaped, South | East, -0.2, -0.02, Ratio::Wide, W, H).w, shaped.w - 0.2));
  const Crop tiny = dragCrop(start, North | West, 1, 1, Ratio::Free, W, H);
  CHECK(tiny.w > 0.01 && tiny.h > 0.01);

  auto photo = [](auto pixel) {
    std::vector<uint8_t> bgra;
    for (int i = 0; i < 64 * 64; i++) {
      const std::array<int, 3> rgb = pixel(i);
      for (const int v : {rgb[2], rgb[1], rgb[0], 255}) bgra.push_back(uint8_t(v));
    }
    return automatic(bgra.data(), 64 * 64);
  };
  using Rgb = std::array<int, 3>;
  CHECK(photo([](int i) { return Rgb{20 + i % 30, 20 + i % 30, 20 + i % 30}; })[Brightness] > 20);
  CHECK(photo([](int i) { return Rgb{215 + i % 30, 215 + i % 30, 215 + i % 30}; })[Brightness] < -20);
  CHECK(photo([](int) { return Rgb{90, 120, 190}; })[Temperature] > 0);
  CHECK(photo([](int) { return Rgb{200, 130, 80}; })[Temperature] < 0);
  for (const double v : photo([](int i) { return Rgb{i % 256, i % 256, i % 256}; })) CHECK(std::fabs(v) <= 15);

  e = {};
  CHECK(!changed(e));
  e.ratio = Ratio::Square;
  CHECK(!changed(e));
  e.setEffect(Bw, 0);
  CHECK(!changed(e));
  e.setEffect(Bw, 70);
  CHECK(changed(e));
  Edit a, b;
  a.turn = 1;
  b.turn = 2;
  History history;
  history.push(a);
  history.push(b);
  history.push(b);
  CHECK(history.undo() == a && history.undo() == Edit{} && !history.canUndo());
  CHECK(history.redo() == a);
  Edit c;
  c.straighten = 4;
  history.push(c);
  CHECK(!history.canRedo() && history.undo() == a);
  for (int i = 1; i <= 150; i++) {
    c.straighten = i / 10.0;
    history.push(c);
  }
  int steps = 0;
  for (; history.canUndo(); steps++) history.undo();
  CHECK(steps == 100);
}

// --- The files, as Chrono 1's edit.rs checks its own ----------------------------------------

using Bytes = std::vector<uint8_t>;

Bytes slurp(const std::wstring& path) {
  std::ifstream in(path.c_str(), std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), {});
}
void spill(const std::wstring& path, const Bytes& bytes) {
  std::ofstream(path.c_str(), std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}
bool there(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool holds(const Bytes& bytes, const std::string& part) {
  return std::string(bytes.begin(), bytes.end()).find(part) != std::string::npos;
}
// Nothing the editor was writing is left in the folder.
bool tidy(const std::wstring& dir) {
  for (const std::wstring& folder : {dir, dir + L"\\Originales de Chrono"}) {
    WIN32_FIND_DATAW found;
    HANDLE h = FindFirstFileW((folder + L"\\*.chrono-tmp").c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) continue;
    FindClose(h);
    return false;
  }
  return true;
}

Upright plain(UINT w, UINT h, int r, int g, int b, int a = 255) {
  Upright px{w, h};
  for (UINT i = 0; i < w * h; i++)
    for (const int v : {b, g, r, a}) px.bgra.push_back(uint8_t(v));
  return px;
}

const std::string kPreview = "\xff\xd8LA-CARA\xff\xd9";
const std::string kTaken = "2024:05:06 07:08:09";

// A big-endian EXIF: orientation 6 (turned a quarter right), the date taken in the Exif IFD, and a
// second IFD with a JPEG preview.
Bytes exifChunk() {
  Bytes c = {'M', 'M', 0, 42, 0, 0, 0, 8};
  auto add = [&](std::initializer_list<int> v) {
    for (int x : v) c.push_back(uint8_t(x));
  };
  add({0, 2, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0x87, 0x69, 0, 4, 0, 0, 0, 1, 0, 0, 0, 38, 0, 0, 0, 76});
  add({0, 1, 0x90, 0x03, 0, 2, 0, 0, 0, 20, 0, 0, 0, 56, 0, 0, 0, 0});
  c.insert(c.end(), kTaken.begin(), kTaken.end());
  c.push_back(0);
  add({0, 3, 0x01, 0x03, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0x02, 0x01, 0, 4, 0, 0, 0, 1, 0, 0, 0, 118});
  add({0x02, 0x02, 0, 4, 0, 0, 0, 1, 0, 0, 0, 11, 0, 0, 0, 0});
  c.insert(c.end(), kPreview.begin(), kPreview.end());
  return c;
}

// A 4 × 2 JPEG stored sideways (orientation 6), so it shows 2 × 4.
void cameraPhoto(const std::wstring& path) {
  const std::wstring bare = path + L".jpg";
  CHECK(saveCopy(path, plain(4, 2, 200, 200, 200), bare).empty());
  Bytes file = slurp(bare), exif = exifChunk(), part = {0xff, 0xe1, 0, uint8_t(exif.size() + 8), 'E', 'x', 'i', 'f', 0, 0};
  DeleteFileW(bare.c_str());
  part.insert(part.end(), exif.begin(), exif.end());
  file.insert(file.begin() + 2, part.begin(), part.end());
  spill(path, file);
}

std::wstring fresh(const std::wstring& root) {
  static int n = 0;
  const std::wstring dir = root + L"\\caso-" + std::to_wstring(++n);
  CHECK(CreateDirectoryW(dir.c_str(), nullptr));
  return dir;
}

bool shows(const std::wstring& photo, UINT w, UINT h, int r, int g, int b, int a = 255, int by = 8) {
  Upright px;
  if (!decodeUpright(photo, px).empty() || px.w != w || px.h != h) return false;
  const int want[] = {b, g, r, a};
  for (size_t i = 0; i < px.bgra.size(); i++)
    if (std::abs(px.bgra[i] - want[i % 4]) > by) return false;
  return true;
}

void files(const std::wstring& root) {
  const Upright red = plain(2, 4, 255, 0, 0), blue = plain(2, 4, 0, 0, 255);
  {  // The first original stays aside, and the camera's data goes along.
    const std::wstring dir = fresh(root), photo = dir + L"\\foto.jpg", backup = dir + L"\\Originales de Chrono\\foto.jpg";
    cameraPhoto(photo);
    const Bytes original = slurp(photo);
    CHECK(holds(original, kPreview) && shows(photo, 2, 4, 200, 200, 200));
    CHECK(!hasBackup(photo) && replace(photo, red).empty());
    CHECK(slurp(backup) == original && hasBackup(photo) && shows(photo, 2, 4, 255, 0, 0));
    CHECK(GetFileAttributesW((dir + L"\\Originales de Chrono").c_str()) & FILE_ATTRIBUTE_HIDDEN);
    CHECK(!holds(slurp(photo), kPreview) && holds(slurp(photo), kTaken));
    CHECK(replace(photo, blue).empty() && slurp(backup) == original && shows(photo, 2, 4, 0, 0, 255) && tidy(dir));
    // Back, with another photo's original still in the folder.
    const std::wstring other = dir + L"\\otra.png";
    CHECK(saveCopy(photo, plain(3, 3, 1, 2, 3), other).empty());
    const Bytes second = slurp(other);
    CHECK(replace(other, plain(3, 3, 4, 5, 6)).empty());
    CHECK(restore(photo).empty() && slurp(photo) == original && !hasBackup(photo) && !there(backup + L".chrono"));
    CHECK(there(dir + L"\\Originales de Chrono"));
    CHECK(restore(other).empty() && slurp(other) == second && !there(dir + L"\\Originales de Chrono"));
    CHECK(!restore(photo).empty() && slurp(photo) == original && tidy(dir));
  }
  {  // Another photo with the same name keeps its own original.
    const std::wstring dir = fresh(root), photo = dir + L"\\foto.jpg", kept = dir + L"\\Originales de Chrono";
    cameraPhoto(photo);
    const Bytes first = slurp(photo);
    CHECK(replace(photo, red).empty());
    DeleteFileW(photo.c_str());
    CHECK(saveCopy(dir + L"\\nada.png", plain(40, 30, 0, 255, 0), photo).empty());
    const Bytes second = slurp(photo);
    CHECK(!hasBackup(photo) && !restore(photo).empty() && slurp(photo) == second);
    CHECK(replace(photo, plain(40, 30, 0, 0, 255)).empty());
    CHECK(slurp(kept + L"\\foto.jpg") == second && slurp(kept + L"\\foto (anterior).jpg") == first);
    CHECK(hasBackup(photo) && restore(photo).empty() && slurp(photo) == second);
    // The one set aside stays, and is no original of a photo that takes its name.
    const std::wstring namesake = dir + L"\\foto (anterior).jpg";
    spill(namesake, {'o', 't', 'r', 'a'});
    CHECK(!hasBackup(namesake) && !restore(namesake).empty() && slurp(kept + L"\\foto (anterior).jpg") == first);
    // And a third goes to the next free name.
    CHECK(replace(photo, plain(40, 30, 9, 9, 9)).empty());
    DeleteFileW(photo.c_str());
    CHECK(saveCopy(dir + L"\\nada.png", plain(10, 10, 1, 1, 1), photo).empty() && replace(photo, red).empty());
    CHECK(slurp(kept + L"\\foto (anterior 2).jpg") == second && slurp(kept + L"\\foto (anterior).jpg") == first);
    CHECK(tidy(dir));
  }
  {  // An original from before the records is still one; one whose record makes no sense is not.
    const std::wstring dir = fresh(root), photo = dir + L"\\foto.jpg", backup = dir + L"\\Originales de Chrono\\foto.jpg";
    cameraPhoto(photo);
    const Bytes original = slurp(photo);
    CHECK(replace(photo, red).empty() && DeleteFileW((backup + L".chrono").c_str()) && hasBackup(photo));
    CHECK(replace(photo, blue).empty() && slurp(backup) == original);
    const Bytes record = slurp(backup + L".chrono");
    for (const std::string& bad : {std::string("x"), std::string(""), std::string("12"), std::string("1 2 3"),
                                   std::string(record.begin(), record.end()) + "\n"}) {
      spill(backup + L".chrono", Bytes(bad.begin(), bad.end()));
      CHECK(!hasBackup(photo) && !restore(photo).empty() && shows(photo, 2, 4, 0, 0, 255));
    }
    // A date within two seconds (a memory card's) is the same photo's; past them, it is not.
    unsigned long long size = 0, date = 0;
    sscanf_s(std::string(record.begin(), record.end()).c_str(), "%llu %llu", &size, &date);
    for (const long long off : {1900000000ll, -1900000000ll, 2100000000ll, -2100000000ll}) {
      const std::string text = std::to_string(size) + " " + std::to_string(date + off);
      spill(backup + L".chrono", Bytes(text.begin(), text.end()));
      CHECK(hasBackup(photo) == (std::abs(off) < 2000000000ll));
    }
    spill(backup + L".chrono", record);
    CHECK(restore(photo).empty() && slurp(photo) == original && !there(dir + L"\\Originales de Chrono"));
  }
  {  // A save that fails leaves the photo as it was and no original behind.
    const std::wstring dir = fresh(root), photo = dir + L"\\foto.jpg", kept = dir + L"\\Originales de Chrono";
    cameraPhoto(photo);
    const Bytes original = slurp(photo);
    // A folder where the temporary file would go.
    CreateDirectoryW((photo + L".chrono-tmp").c_str(), nullptr);
    CHECK(!replace(photo, red).empty() && slurp(photo) == original && !hasBackup(photo) && !there(kept));
    RemoveDirectoryW((photo + L".chrono-tmp").c_str());
    // The photo held by another program, which lets it be read but not replaced.
    HANDLE held = CreateFileW(photo.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!replace(photo, red).empty() && slurp(photo) == original && !there(kept) && tidy(dir));
    CloseHandle(held);
    // Held only for a moment: it waits.
    held = CreateFileW(photo.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::thread release([held] {
      Sleep(200);
      CloseHandle(held);
    });
    CHECK(replace(photo, red).empty() && shows(photo, 2, 4, 255, 0, 0) && slurp(kept + L"\\foto.jpg") == original);
    release.join();
    // Held while saving again or going back: the edited photo and the original both stay.
    const Bytes edited = slurp(photo);
    held = CreateFileW(photo.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!replace(photo, blue).empty() && !restore(photo).empty());
    CloseHandle(held);
    CHECK(slurp(photo) == edited && slurp(kept + L"\\foto.jpg") == original && hasBackup(photo) && tidy(dir));
    // The original or its record held by another program, not even to be read.
    for (const wchar_t* name : {L"\\foto.jpg", L"\\foto.jpg.chrono"}) {
      held = CreateFileW((kept + name).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      CHECK(!restore(photo).empty());
      if (name[9]) CHECK(!replace(photo, blue).empty());  // whose original it is can't be told: nothing is written
      CloseHandle(held);
      CHECK(slurp(photo) == edited && slurp(kept + L"\\foto.jpg") == original && tidy(dir));
    }
    // A read-only photo is not written over, and its folder stays clean.
    const std::wstring locked = dir + L"\\fija.png";
    CHECK(saveCopy(photo, plain(3, 3, 1, 2, 3), locked).empty());
    const Bytes fixed = slurp(locked);
    SetFileAttributesW(locked.c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(!replace(locked, plain(3, 3, 9, 9, 9)).empty() && slurp(locked) == fixed && !hasBackup(locked));
    CHECK(!there(kept + L"\\fija.png") && tidy(dir));
    SetFileAttributesW(locked.c_str(), FILE_ATTRIBUTE_NORMAL);
    // A photo that is gone, with nothing to keep.
    CHECK(!replace(dir + L"\\falta.png", red).empty() && !there(dir + L"\\falta.png"));
    CHECK(!there(kept + L"\\falta.png") && tidy(dir));
    // A file where the originals' folder would go.
    const std::wstring blocked = fresh(root), shut = blocked + L"\\foto.jpg";
    cameraPhoto(shut);
    spill(blocked + L"\\Originales de Chrono", {'x'});
    CHECK(!replace(shut, red).empty() && slurp(shut) == original && slurp(blocked + L"\\Originales de Chrono").size() == 1);
  }
  {  // Pictures that move are told apart and not replaced.
    const std::wstring dir = fresh(root);
    auto chunk = [](const char* kind, size_t size) {
      Bytes c = {0, 0, uint8_t(size >> 8), uint8_t(size), uint8_t(kind[0]), uint8_t(kind[1]), uint8_t(kind[2]), uint8_t(kind[3])};
      c.resize(c.size() + size + 4);
      return c;
    };
    auto png = [](std::initializer_list<Bytes> chunks) {
      Bytes all = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
      for (auto& c : chunks) all.insert(all.end(), c.begin(), c.end());
      return all;
    };
    auto webp = [](uint8_t flags) {
      Bytes w = {'R', 'I', 'F', 'F', 0x1e, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'X', 10, 0, 0, 0, flags};
      w.resize(30);
      return w;
    };
    const std::tuple<const wchar_t*, Bytes, bool> cases[] = {
        {L"animada.png", png({chunk("IHDR", 13), chunk("iCCP", 300), chunk("acTL", 8)}), true},
        {L"quieta.png", png({chunk("IHDR", 13), chunk("IDAT", 4), chunk("acTL", 8)}), false},
        {L"animada.webp", webp(0x02), true},
        {L"quieta.webp", webp(0x10), false},
        {L"corta.png", {0x89, 'P', 'N', 'G'}, false}};
    for (auto& [name, bytes, moves] : cases) {
      const std::wstring path = dir + L"\\" + name;
      spill(path, bytes);
      CHECK(animated(path) == moves);
      if (moves) CHECK(!replace(path, red).empty() && slurp(path) == bytes && !there(dir + L"\\Originales de Chrono"));
    }
  }
  {  // A copy goes elsewhere and never over the photo or its original, in every format.
    const std::wstring dir = fresh(root), photo = dir + L"\\foto.jpg";
    cameraPhoto(photo);
    const Bytes original = slurp(photo);
    CHECK(!saveCopy(photo, red, photo).empty() && !saveCopy(photo, red, dir + L"\\FOTO.JPG").empty());
    CHECK(!saveCopy(photo, red, dir + L"\\copia.avif").empty() && slurp(photo) == original);
    CHECK(replace(photo, red).empty());
    CHECK(!saveCopy(photo, blue, dir + L"\\Originales de Chrono\\foto.jpg").empty());
    CHECK(slurp(dir + L"\\Originales de Chrono\\foto.jpg") == original && restore(photo).empty());
    for (const wchar_t* ext : {L"jpg", L"jpeg", L"jfif", L"png", L"webp", L"bmp", L"tif", L"tiff"}) {
      const std::wstring copy = dir + L"\\copia." + ext;
      const bool jpeg = ext[0] == L'j', exif = jpeg || ext[0] == L'p' || ext[0] == L'w';
      CHECK(saveCopy(photo, plain(5, 3, 10, 120, 230, 128), copy).empty());
      CHECK(shows(copy, 5, 3, 10, 120, 230, jpeg ? 255 : 128, jpeg ? 8 : 0));
      CHECK(holds(slurp(copy), kTaken) == exif && !holds(slurp(copy), kPreview));
      CHECK(saveCopy(photo, plain(5, 3, 10, 120, 230), copy).empty());
      CHECK(shows(copy, 5, 3, 10, 120, 230, 255, jpeg ? 8 : 0));
      // Saved over, from its own EXIF this time.
      CHECK(replace(copy, plain(7, 2, 230, 120, 10)).empty() && shows(copy, 7, 2, 230, 120, 10, 255, jpeg ? 8 : 0));
      CHECK(holds(slurp(copy), kTaken) == exif);
    }
    CHECK(slurp(photo) == original && tidy(dir));
  }
  {  // Formats it cannot write, and the originals themselves, are not replaced.
    const std::wstring dir = fresh(root), kept = dir + L"\\ORIGINALES DE CHRONO";
    for (const wchar_t* name : {L"\\foto.avif", L"\\dibujo.svg", L"\\animada.gif"}) {
      spill(dir + name, {'x'});
      CHECK(!replace(dir + name, red).empty() && slurp(dir + name).size() == 1);
    }
    CreateDirectoryW(kept.c_str(), nullptr);
    CHECK(saveCopy(dir + L"\\nada.png", red, kept + L"\\foto.png").empty());
    const Bytes inside = slurp(kept + L"\\foto.png");
    CHECK(!replace(kept + L"\\foto.png", blue).empty() && slurp(kept + L"\\foto.png") == inside);
  }
  {  // A path past 260 characters, with accents.
    std::wstring dir = fresh(root);
    for (int i = 0; i < 6; i++) {
      dir += L"\\una carpeta con un nombre bastante largo, ñandú " + std::to_wstring(i);
      CreateDirectoryW(longPath(dir).c_str(), nullptr);
    }
    const std::wstring photo = dir + L"\\canción.png";
    CHECK(photo.size() > 260 && saveCopy(dir + L"\\nada.png", plain(2, 4, 1, 2, 3), photo).empty());
    CHECK(replace(photo, red).empty() && hasBackup(photo) && shows(photo, 2, 4, 255, 0, 0));
    CHECK(restore(photo).empty() && shows(photo, 2, 4, 1, 2, 3) && !hasBackup(photo));
  }
}

// --- Running an edit ----------------------------------------------------------------------------

bool readEdit(const std::wstring& path, Edit& e) {
  const Bytes text = slurp(path);
  Json json;
  if (!Json::parse(std::string(text.begin(), text.end()), json)) return false;
  static const char* lights[] = {"brightness", "contrast", "highlights", "shadows", "temperature", "saturation"};
  static const char* effects[] = {"bw", "sepia", "warm", "cool", "sharpen", "soft", "glow", "vignette", "grain"};
  e.turn = int(json["turn"].number());
  e.straighten = json["straighten"].number();
  const Json& c = json["crop"];
  e.crop = {c["x"].number(), c["y"].number(), c["w"].number(1), c["h"].number(1)};
  for (int i = 0; i < kLights; i++) e.light[i] = json["light"][lights[i]].number();
  for (int i = 0; i < kEffects; i++)
    if (const double v = json["effects"][effects[i]].number()) e.setEffect(Effect(i), v);
  return true;
}

int fail(const std::wstring& error) {
  printf("%s\n", narrow(error).c_str());
  return 1;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  SetConsoleOutputCP(CP_UTF8);
  std::vector<std::wstring> a(argv + 1, argv + argc);
  if (a.size() == 2 && a[0] == L"test") {
    arithmetic();
    files(a[1]);
    printf("%d checks, %d failed\n", gChecked, gFailed);
    return gFailed ? 1 : 0;
  }
  if (a.size() == 2 && a[0] == L"restore") {
    const std::wstring error = restore(a[1]);
    return error.empty() ? 0 : fail(error);
  }
  Upright photo, out;
  Edit e;
  if (a.size() < 2) return 2;
  if (const std::wstring error = decodeUpright(a[1], photo); !error.empty()) return fail(error);
  if (a[0] == L"auto") {
    Upright reduced;
    if (!shrink(photo, 256, 256, reduced)) return 1;
    for (const double v : automatic(reduced.bgra.data(), size_t(reduced.w) * reduced.h)) printf("%g ", v);
    printf("\n");
    return 0;
  }
  if (a.size() < 3 || !readEdit(a[2], e)) return 2;
  Renderer renderer;
  if (!renderer.init()) return fail(L"no device");
  if (a[0] == L"render" && a.size() == 5) {
    ComPtr<ID3D11Texture2D> texture;
    if (!renderer.setPhoto(photo, photo.w, photo.h) || !renderer.draw(e, _wtof(a[4].c_str()), texture) ||
        !renderer.read(texture.Get(), out))
      return fail(L"draw");
  } else if (const std::wstring error = renderer.full(photo, e, out); !error.empty()) {
    return fail(error);
  }
  std::wstring error;
  if (a[0] == L"render" && a.size() >= 4) error = saveCopy(L"nada", out, a[3]);
  else if (a[0] == L"save") error = replace(a[1], out);
  else if (a[0] == L"copy" && a.size() == 4) error = saveCopy(a[1], out, a[3]);
  else return 2;
  return error.empty() ? 0 : fail(error);
}
