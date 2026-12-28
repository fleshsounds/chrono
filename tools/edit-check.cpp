// Checks the editor without a window, how folders are listed and what the text field does with its keys
// (not part of Chrono):
//   edit-check test <folder>                      the arithmetic, what the editor draws, the field, and the
//                                                 files it writes and lists, in an empty folder
//   edit-check render <photo> <edit.json> <out.png> [scale]
//                                                 the edit drawn at full size, or at a screen's scale
//   edit-check auto <photo>                       what "Automático" picks
//   edit-check save <photo> <edit.json>           "Guardar", and then
//   edit-check restore <photo>                    "Volver a la original"
//   edit-check copy <photo> <edit.json> <dest>    "Guardar copia"
//   edit-check thumb <photo> <out.png> [side]     its thumbnail, `side` pixels on its shorter side
//   edit-check frames <photo> <folder> [count]    what the viewer gets of it: each frame as a PNG (of an
//                                                 animation too long to hold whole, `count` as it plays)
// An edit is Chrono 1's JSON (src/lib/edit.ts). Renders are straight BGRA PNGs.
#include "edit_files.h"
#include "edit_render.h"
#include "image.h"
#include "json.h"
#include "library_file.h"
#include "photo_card.h"
#include "reel.h"
#include "svg.h"
#include "widgets.h"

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

  // With no straightening a crop takes whole pixels, inside the photo, whichever way it is turned.
  for (const Crop& crop : {Crop{0.1234, 0.2345, 0.5013, 0.4021}, Crop{0.6663, 0.5012, 0.3337, 0.4988},
                           Crop{0.0012, 0.0017, 0.9988, 0.9983}, Crop{0.9984, 0.9984, 0.0016, 0.0016}})
    for (int turn = 0; turn < 4; turn++) {
      e = {};
      e.turn = turn;
      e.crop = crop;
      const Size out = outputSize(e, 1001, 777);
      const Affine map = sourceMap(e, 1001, 777);
      for (const auto& [x, y] : {map(0, 0), map(out.w, out.h)})
        CHECK(close(x, std::round(x)) && close(y, std::round(y)) && x >= -1e-6 && x <= 1001 + 1e-6 && y >= -1e-6 &&
              y <= 777 + 1e-6);
    }
}

// --- What it draws ------------------------------------------------------------------------------

const uint8_t* pixelAt(const Upright& px, UINT x, UINT y) { return &px.bgra[(size_t(y) * px.w + x) * 4]; }

// Whether every pixel that shows of a drawing has one same color (`bgr`), give or take a level. A drawing
// for the screen has it premultiplied, by an alpha rounded too, and maybe from a smaller copy: two levels.
bool allOf(const Upright& px, const std::array<int, 3>& bgr, bool premultiplied) {
  const double most = premultiplied ? 2 : 1;
  for (size_t i = 0; i < px.bgra.size(); i += 4) {
    const int a = px.bgra[i + 3];
    if (a < 2) continue;  // (one level of alpha cannot tell a color from the next)
    for (int c = 0; c < 3; c++)
      if (std::abs(px.bgra[i + c] - (premultiplied ? bgr[c] * a / 255.0 : bgr[c])) > most) return false;
  }
  return true;
}

void drawing() {
  Renderer renderer;
  CHECK(renderer.init());
  if (!renderer) return;
  // A crop with nothing else copies the photo's own pixels, in the file and on screen: noise wider than a
  // tile, first opaque and then with every alpha there is.
  for (const bool alpha : {false, true}) {
    Upright photo{2301, 203};
    photo.alpha = alpha;
    uint32_t seed = 1;
    for (size_t i = 0; i < size_t(photo.w) * photo.h * 4; i++) {
      seed = seed * 1664525u + 1013904223u;
      photo.bgra.push_back(i % 4 == 3 && !alpha ? 255 : uint8_t(seed >> 24));
    }
    for (int turn = 0; turn < 4; turn++) {
      Edit e;
      e.turn = turn;
      e.crop = {0.0234, 0.2345, 0.9513, 0.7021};
      Upright saved, shown;
      ComPtr<ID3D11Texture2D> texture;
      CHECK(renderer.full(photo, e, saved).empty());
      CHECK(renderer.setPhoto(photo, photo.w, photo.h) && renderer.draw(e, 1, texture) && renderer.read(texture.Get(), shown));
      CHECK(shown.w == saved.w && shown.h == saved.h);
      const Affine map = sourceMap(e, photo.w, photo.h);
      size_t moved = 0, unlike = 0;
      for (UINT y = 0; y < saved.h; y++)
        for (UINT x = 0; x < saved.w; x++) {
          const auto [sx, sy] = map(x + 0.5, y + 0.5);
          const uint8_t *from = pixelAt(photo, UINT(sx), UINT(sy)), *to = pixelAt(saved, x, y), *on = pixelAt(shown, x, y);
          const int a = from[3];
          bool same = to[3] == a, alike = on[3] == a;
          for (int c = 0; c < 3; c++) {
            if (a > 1) same = same && to[c] == from[c];
            alike = alike && std::abs(on[c] - from[c] * a / 255.0) < 0.6;
          }
          moved += !same;
          unlike += !alike;
        }
      CHECK(moved == 0);
      CHECK(unlike == 0);
    }
  }
  // A drawing in one color over nothing keeps it to its very edge, whatever color hides where nothing
  // shows: straightened, seen small, and with the effects that mix each pixel with those around it.
  for (const int under : {0, 255}) {
    Upright figure{400, 300};
    figure.alpha = true;
    for (int y = 0; y < 300; y++)
      for (int x = 0; x < 400; x++) {
        const double a = std::clamp(100.5 - std::hypot(x - 200, y - 150), 0.0, 1.0);
        for (const int v : {40, 40, 220}) figure.bgra.push_back(uint8_t(a > 0 ? v : under));
        figure.bgra.push_back(uint8_t(jsRound(a * 255)));
      }
    Edit straightened;
    straightened.straighten = 10;
    Edit mixed = straightened;
    for (const Effect effect : {Sharpen, Soft, Glow}) mixed.setEffect(effect, 80);
    for (const Edit& e : {Edit{}, straightened, mixed}) {
      Upright saved;
      CHECK(renderer.full(figure, e, saved).empty());
      const uint8_t* middle = pixelAt(saved, 200, 150);
      const std::array<int, 3> color = {middle[0], middle[1], middle[2]};
      CHECK(allOf(saved, color, false));
      CHECK(renderer.setPhoto(figure, figure.w, figure.h));
      for (const double scale : {1.0, 0.4, 0.13}) {
        Upright shown;
        ComPtr<ID3D11Texture2D> texture;
        CHECK(renderer.draw(e, scale, texture) && renderer.read(texture.Get(), shown));
        CHECK(allOf(shown, color, true));
      }
    }
    // The same from a smaller copy, as the effects' bubbles and a photo too large for the card show it.
    Upright smaller, shown;
    ComPtr<ID3D11Texture2D> texture;
    CHECK(shrink(figure, 100, 75, smaller) && renderer.setPhoto(smaller, figure.w, figure.h));
    CHECK(renderer.draw({}, 0.25, texture) && renderer.read(texture.Get(), shown));
    CHECK(allOf(shown, {40, 40, 220}, true));
  }
}

// --- The text field ------------------------------------------------------------------------------

// A key pressed in `f` with these held, as GetKeyState tells them to this thread.
bool press(TextField& f, WPARAM vk, std::initializer_list<int> held = {}) {
  BYTE keyboard[256] = {};
  for (const int k : held) keyboard[k] = 0x80;
  SetKeyboardState(keyboard);
  const bool took = fieldKey(f, vk, nullptr);
  BYTE none[256] = {};
  SetKeyboardState(none);
  return took;
}

TextField typed(const std::wstring& text) {
  TextField f;
  for (const wchar_t c : text) fieldChar(f, c);
  return f;
}

void field() {
  // An emoji is two units: the keys go over both, and erase both.
  const std::wstring emoji = L"\U0001F600";
  TextField f = typed(L"Playa " + emoji);
  CHECK(f.caret == 8);
  press(f, VK_LEFT);
  CHECK(f.caret == 6);
  press(f, VK_RIGHT);
  CHECK(f.caret == 8);
  press(f, VK_LEFT, {VK_SHIFT});
  CHECK(f.caret == 6 && f.anchor == 8);
  press(f, VK_END);
  press(f, VK_BACK);
  CHECK(f.text == L"Playa ");
  f = typed(emoji + L"a");
  press(f, VK_HOME);
  press(f, VK_DELETE);
  CHECK(f.text == L"a" && f.caret == 0);
  press(f, VK_LEFT);
  press(f, VK_BACK);
  CHECK(f.text == L"a" && f.caret == 0);
  // The limit takes one whole or not at all.
  const TextField empty;
  CHECK(typed(std::wstring(empty.limit, L'a') + L"b").text.size() == empty.limit);
  CHECK(typed(std::wstring(empty.limit - 1, L'a') + emoji).text == std::wstring(empty.limit - 1, L'a'));
  CHECK(typed(std::wstring(empty.limit - 2, L'a') + emoji).text.size() == empty.limit);
  // Ctrl+A marks it all; AltGr+A only writes its letter.
  f = typed(L"Mam");
  CHECK(!press(f, 'A', {VK_CONTROL, VK_MENU}) && f.anchor == 3);
  fieldChar(f, L'\u0105');
  CHECK(f.text == L"Mam\u0105");
  CHECK(press(f, 'A', {VK_CONTROL}) && f.anchor == 0 && f.caret == 4);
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
      // (a JPEG has no transparency: what shows through is white)
      CHECK(jpeg ? shows(copy, 5, 3, 132, 187, 242, 255, 8) : shows(copy, 5, 3, 10, 120, 230, 128, 0));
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

// --- library.json ------------------------------------------------------------------------------

// What a JSON string says, or "refused".
std::string said(const std::string& text) {
  Json j;
  return Json::parse(text, j) && j.type == Json::String ? j.s : "refused";
}

void texts() {
  const std::string accent = R"("\u00e1")", pair = R"("\uD83D\uDE00")";
  CHECK(said(accent) == "\xC3\xA1" && said(pair) == "\xF0\x9F\x98\x80");
  // A path whose backslashes were not doubled, or an escape cut short: a damaged file, not a crash.
  for (const char* text : {R"("C:\uploads\a.jpg")",R"("\u12")", R"("\u12zz")", R"("\u-123")", R"("\u 123")", R"("\uD83D\uZZZZ")"})
    CHECK(said(text) == "refused");
  CHECK(lower(L"ÑANDÚ Çá.JPG") == L"ñandú çá.jpg" && lower(L"").empty());
}

void libraryFile(const std::wstring& root) {
  using library_file::Found;
  const std::wstring dir = fresh(root), path = dir + L"\\library.json";
  std::string text = "before";
  CHECK(library_file::read(path, text) == Found::Missing && text.empty());
  CHECK(library_file::read(dir + L"\\nada\\library.json", text) == Found::Missing);
  const std::string large(3 << 20, 'a');
  CHECK(library_file::write(path, large) == ERROR_SUCCESS);
  CHECK(library_file::read(path, text) == Found::Whole && text == large);

  // Another program has it: neither missing nor empty, and as it was once it is let go.
  HANDLE held = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  CHECK(library_file::read(path, text) == Found::Held && text.empty());
  CHECK(library_file::write(path, "new") != ERROR_SUCCESS && !there(path + L".tmp"));
  CHECK(library_file::setAside(path).empty());
  CloseHandle(held);
  CHECK(library_file::read(path, text) == Found::Whole && text == large);

  // Each damaged file keeps its own name.
  for (const auto& [name, content] : {std::pair{L"library.json.backup", "first"}, std::pair{L"library.json.2.backup", "second"},
                                      std::pair{L"library.json.3.backup", "third"}}) {
    library_file::write(path, content);
    CHECK(library_file::setAside(path) == dir + L"\\" + name && !there(path));
  }
  CHECK(library_file::read(path + L".backup", text) == Found::Whole && text == "first");
  CHECK(library_file::read(path + L".2.backup", text) == Found::Whole && text == "second");

  // One that can be read but not moved is copied.
  library_file::write(path, "fourth");
  held = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  const std::wstring copy = library_file::setAside(path);
  CloseHandle(held);
  CHECK(library_file::read(copy, text) == Found::Whole && text == "fourth" && there(path));
}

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

// --- Files' names, drives and folders (image.h) ---------------------------------------------------

void folders(const std::wstring& root) {
  CHECK(nameOf(L"C:\\fotos\\playa.jpg") == L"playa.jpg" && nameOf(L"C:\\fotos") == L"fotos");
  CHECK(nameOf(L"playa.jpg") == L"playa.jpg");
  // A whole drive has no name of its own: its path stands for it.
  CHECK(nameOf(L"D:\\") == L"D:\\" && nameOf(L"\\\\?\\D:\\") == L"D:\\");

  CHECK(driveOf(L"D:\\") == L"d:\\" && driveOf(L"D:\\fotos\\playa.jpg") == L"d:\\");
  CHECK(driveOf(L"\\\\?\\D:\\playa.jpg") == L"d:\\");
  CHECK(driveOf(L"\\\\NAS\\Fotos\\2024\\playa.jpg") == L"\\\\nas\\fotos\\");
  CHECK(driveOf(L"\\\\NAS\\Fotos") == L"\\\\nas\\fotos\\");
  CHECK(driveOf(L"\\\\?\\UNC\\NAS\\Fotos\\playa.jpg") == L"\\\\nas\\fotos\\");
  CHECK(driveOf(L"playa.jpg").empty() && driveOf(L"").empty() && driveOf(L"\\\\NAS").empty());

  const std::wstring dir = fresh(root), photo = dir + L"\\playa.jpg", online = dir + L"\\nube.jpg";
  spill(photo, {1, 2, 3});
  spill(online, {4, 5});
  spill(dir + L"\\notas.txt", {6});
  SetFileAttributesW(online.c_str(), FILE_ATTRIBUTE_OFFLINE);
  bool ok = false;
  const std::vector<Entry> files = listFolder(dir, ok);
  CHECK(ok && files.size() == 2);
  // The same with the slash a whole drive's path ends in, and never two of them.
  CHECK(listFolder(dir + L"\\", ok) == files && ok);
  for (auto& file : files) {
    Entry same;
    CHECK(statFile(file.path, same) && same == file && file.path == dir + L"\\" + file.name);
    CHECK(onlineOnly(file) == (file.path == online));
  }
  CHECK(listFolder(dir, ok, [] { return true; }).empty() && !ok);
  CHECK(listFolder(dir + L"\\no está", ok).empty() && !ok);
}

int fail(const std::wstring& error) {
  printf("%s\n", narrow(error).c_str());
  return 1;
}

// --- What is read of a photo -----------------------------------------------------------------------

std::unique_ptr<Decoded> decodedOf(const std::wstring& photo) {
  constexpr UINT kMostSide = 16384;
  return std::unique_ptr<Decoded>(decode(photo, kMostSide, [] { return false; }));
}

// A reel's next frame, once it has it; null when none comes in a while.
std::unique_ptr<Decoded> nextOf(Reel& reel) {
  constexpr int kTries = 400;
  for (int i = 0; i < kTries; i++, Sleep(5))
    if (auto frame = reel.next()) return frame;
  return nullptr;
}

// A decoded frame's pixels without their alpha in them, as saveCopy writes them.
Upright straight(const Decoded& d, size_t frame) {
  Upright px{d.width, d.height, d.frames[frame]};
  for (size_t i = 0; i < px.bgra.size(); i += 4)
    if (const int a = px.bgra[i + 3])
      for (size_t c = 0; c < 3; c++) px.bgra[i + c] = uint8_t(std::min(255, (px.bgra[i + c] * 255 + a / 2) / a));
  return px;
}

// A PNG's chunks, and a chunk as it goes in the file.
struct PngChunk {
  std::string kind;
  Bytes data;
};
void appendNumber(Bytes& out, size_t v, int bytes) {
  for (int i = bytes; i-- > 0;) out.push_back(uint8_t(v >> 8 * i));
}
std::vector<PngChunk> chunksOf(const Bytes& png) {
  std::vector<PngChunk> all;
  for (size_t at = 8; at + 12 <= png.size();) {
    const size_t size = size_t(png[at]) << 24 | png[at + 1] << 16 | png[at + 2] << 8 | png[at + 3];
    all.push_back({std::string(&png[at + 4], &png[at + 4] + 4), Bytes(&png[at + 8], &png[at + 8] + size)});
    at += 12 + size;
  }
  return all;
}
Bytes pngOf(const std::vector<PngChunk>& chunks) {
  Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  for (const auto& c : chunks) {
    appendNumber(out, c.data.size(), 4);
    const size_t from = out.size();
    out.insert(out.end(), c.kind.begin(), c.kind.end());
    out.insert(out.end(), c.data.begin(), c.data.end());
    appendNumber(out, crc32(&out[from], out.size() - from), 4);
  }
  return out;
}
// A picture's own chunks, with its alpha and its pixels as they are.
std::vector<PngChunk> pictureChunks(const Upright& px) {
  PngChunk header{"IHDR", {}}, data{"IDAT", {0x78, 1, 1}};  // (stored, not compressed)
  appendNumber(header.data, px.w, 4);
  appendNumber(header.data, px.h, 4);
  header.data.insert(header.data.end(), {8, 6, 0, 0, 0});
  Bytes rows;
  for (UINT y = 0; y < px.h; y++) {
    rows.push_back(0);
    for (UINT x = 0; x < px.w; x++)
      for (const int c : {2, 1, 0, 3}) rows.push_back(px.bgra[(size_t(y) * px.w + x) * 4 + c]);
  }
  for (const size_t n : {rows.size(), ~rows.size()}) data.data.insert(data.data.end(), {uint8_t(n), uint8_t(n >> 8)});
  size_t a = 1, b = 0;
  for (const uint8_t v : rows) a = (a + v) % 65521, b = (b + a) % 65521;
  data.data.insert(data.data.end(), rows.begin(), rows.end());
  appendNumber(data.data, b << 16 | a, 4);
  return {header, data, {"IEND", {}}};
}

// A frame of an animated PNG: a patch of one color, where it goes and what becomes of it.
struct Patch {
  Upright px;
  UINT x = 0, y = 0;
  uint8_t disposal = 0, blend = 0;
};
constexpr uint8_t kStays = 0, kCleared = 1, kUndone = 2, kOver = 1;

Bytes animatedPng(const std::vector<Patch>& patches, size_t laps) {
  std::vector<PngChunk> all;
  size_t sequence = 0;
  for (const Patch& p : patches) {
    PngChunk head{"fcTL", {}};
    appendNumber(head.data, sequence++, 4);
    for (const UINT v : {p.px.w, p.px.h, p.x, p.y}) appendNumber(head.data, v, 4);
    appendNumber(head.data, 1, 2);  // a twentieth of a second
    appendNumber(head.data, 20, 2);
    head.data.insert(head.data.end(), {p.disposal, p.blend});
    for (auto& c : pictureChunks(p.px)) {
      if (c.kind == "IHDR" && all.empty()) {
        all.push_back(c);
        PngChunk control{"acTL", {}};
        appendNumber(control.data, patches.size(), 4);
        appendNumber(control.data, laps, 4);
        all.push_back(control);
      }
      if (c.kind != "IDAT") continue;
      if (!head.data.empty()) all.push_back(std::exchange(head, {}));
      if (&p == &patches[0]) {
        all.push_back(c);
        continue;
      }
      PngChunk later{"fdAT", {}};
      appendNumber(later.data, sequence++, 4);
      later.data.insert(later.data.end(), c.data.begin(), c.data.end());
      all.push_back(later);
    }
  }
  all.push_back({"IEND", {}});
  return pngOf(all);
}

// Two frames of one pixel, with Netscape's extension when `again` is not negative.
Bytes smallGif(int again) {
  Bytes g = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 255, 0, 0, 0, 0, 255};
  auto add = [&](std::initializer_list<int> bytes) { g.insert(g.end(), bytes.begin(), bytes.end()); };
  if (again >= 0) {
    add({0x21, 0xff, 11, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 3, 1, again & 255, again >> 8, 0});
  }
  for (int i = 0; i < 2; i++) {
    add({0x21, 0xf9, 4, 0, 5, 0, 0, 0});
    add({0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, i ? 0x4c : 0x44, 1, 0});
  }
  g.push_back(0x3b);
  return g;
}

// A TIFF of white pages of 4 × 4; the `copies` after them are marked as small copies of another.
Bytes tiffOf(int pages, int copies) {
  Bytes t = {'I', 'I', 42, 0};
  auto add = [&](size_t v, int bytes) {
    for (int i = 0; i < bytes; i++) t.push_back(uint8_t(v >> 8 * i));
  };
  constexpr size_t kSide = 4, kPixels = kSide * kSide, kShort = 3, kLong = 4;
  for (int i = 0; i < pages + copies; i++) {
    add(t.size() + 4 + kPixels, 4);  // where its directory is, past its pixels
    const size_t pixels = t.size();
    t.resize(t.size() + kPixels, 255);
    // Its kind, width, height, bits, compression, meaning (0 is black), pixels, rows and their size.
    const std::pair<size_t, size_t> tags[] = {{254, i < pages ? 0 : 1}, {256, kSide}, {257, kSide}, {258, 8}, {259, 1},
                                              {262, 1}, {273, pixels}, {278, kSide}, {279, kPixels}};
    add(std::size(tags), 2);
    for (const auto& [tag, value] : tags) {
      add(tag, 2);
      add(tag == 254 || tag == 273 || tag == 279 ? kLong : kShort, 2);
      add(1, 4);
      add(value, 4);
    }
  }
  add(0, 4);  // no more
  return t;
}

// The pixel of a frame, as 0xAARRGGBB, premultiplied.
uint32_t pixelOf(const std::vector<uint8_t>& frame, UINT width, UINT x, UINT y) {
  uint32_t v;
  memcpy(&v, &frame[(size_t(y) * width + x) * 4], 4);
  return v;
}

void pictures(const std::wstring& root) {
  constexpr uint32_t kRed = 0xffff0000, kBlue = 0xff0000ff, kGreen = 0xff00ff00, kNothing = 0;
  {  // An animated PNG's frames, each in its place, over or instead of what there was.
    const std::wstring dir = fresh(root), photo = dir + L"\\mueve.png";
    const std::vector<Patch> patches = {{plain(8, 6, 255, 0, 0)},
                                        {plain(2, 2, 0, 0, 255), 1, 1, kUndone},
                                        {plain(2, 2, 0, 255, 0), 4, 1, kCleared},
                                        {plain(2, 2, 0, 0, 255, 0), 0, 0, kStays},          // a hole
                                        {plain(2, 2, 0, 0, 255, 128), 6, 4, kStays, kOver}};  // half over
    spill(photo, animatedPng(patches, 2));
    const auto d = decodedOf(photo);
    CHECK(d->ok && d->width == 8 && d->height == 6 && d->frames.size() == 5 && d->laps == 2 && !d->streamed);
    if (d->frames.size() == 5) {
      auto at = [&](size_t frame, UINT x, UINT y) { return pixelOf(d->frames[frame], 8, x, y); };
      CHECK(d->delays == std::vector<int>(5, 50));
      CHECK(at(0, 1, 1) == kRed && at(1, 1, 1) == kBlue && at(1, 3, 1) == kRed);
      CHECK(at(2, 1, 1) == kRed && at(2, 4, 1) == kGreen);                      // undone
      CHECK(at(3, 4, 1) == kNothing && at(3, 6, 1) == kRed);                    // cleared
      CHECK(at(3, 0, 0) == kNothing && at(4, 0, 0) == kNothing);                // in its place
      CHECK(at(4, 6, 4) == 0xff7f0080 && at(4, 5, 4) == kRed);                  // over it
    }
    // The same as it plays: the rest of the first lap, all of the second, and no more.
    Reel reel(nullptr, photo, std::make_shared<PhotoCard>());
    for (const size_t i : {1, 2, 3, 4, 0, 1, 2, 3, 4}) {
      const auto frame = nextOf(reel);
      CHECK(frame && frame->frames.size() == 1 && frame->frames[0] == d->frames[i] && frame->delays[0] == 50);
    }
    Sleep(50);
    CHECK(!reel.next());
    // Still in its light copy, and on its card.
    const std::unique_ptr<Decoded> light(decodePreview(photo, 1000));
    CHECK(light->ok && light->frames.size() == 1 && light->frames[0] == d->frames[0]);
    // One that ends in the middle of a frame shows those before it.
    Bytes cut = slurp(photo);
    cut.resize(cut.size() - 60);
    spill(photo, cut);
    CHECK(decodedOf(photo)->frames.size() == 4);
  }
  {  // A GIF's laps: once when it says nothing, for ever with 0, and one more than it says.
    const std::wstring photo = fresh(root) + L"\\vueltas.gif";
    for (const auto& [again, laps] : {std::pair(-1, 1), std::pair(0, 0), std::pair(1, 2), std::pair(300, 301)}) {
      spill(photo, smallGif(again));
      const auto d = decodedOf(photo);
      CHECK(d->ok && d->frames.size() == 2 && d->laps == laps && d->delays[0] == 50);
    }
  }
  {  // A TIFF of several pages is only saved as a copy; one with a small copy of itself inside is not that.
    const std::wstring dir = fresh(root), pages = dir + L"\\paginas.tif", single = dir + L"\\una.tif";
    spill(pages, tiffOf(3, 0));
    spill(single, tiffOf(1, 1));
    const Bytes before = slurp(pages);
    CHECK(severalPages(pages) && !severalPages(single) && !severalPages(dir + L"\\falta.tif"));
    CHECK(replace(pages, plain(4, 4, 9, 9, 9)) == say::wouldLosePages() && slurp(pages) == before && !hasBackup(pages));
    CHECK(saveCopy(pages, plain(4, 4, 9, 9, 9), dir + L"\\copia.tif").empty() && !severalPages(dir + L"\\copia.tif"));
    CHECK(replace(single, plain(4, 4, 9, 9, 9)).empty());
  }
  {  // A PNG's orientation, from its own chunk, wherever it is and in either order of bytes.
    const std::wstring dir = fresh(root), photo = dir + L"\\acostada.png";
    const auto plainly = pictureChunks(plain(6, 2, 1, 2, 3));
    const Bytes big = {'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 1, 18, 0, 3, 0, 0, 0, 1, 0, 6, 0, 0, 0, 0, 0, 0};
    const Bytes little = {'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 18, 1, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0};
    const Bytes broken = {'M', 'M', 0, 42, 255, 255, 255, 240};
    for (const Bytes& exif : {big, little, broken})
      for (const bool last : {false, true}) {
        auto chunks = plainly;
        chunks.insert(last ? chunks.end() - 1 : chunks.begin() + 1, PngChunk{"eXIf", exif});
        spill(photo, pngOf(chunks));
        const bool turned = exif != broken;
        Upright px;
        CHECK(decodedOf(photo)->orientation == (turned ? 6 : 1));
        CHECK(decodeUpright(photo, px).empty() && px.w == (turned ? 2u : 6u));
        const std::unique_ptr<Decoded> card(decodeThumb(photo, 360));
        CHECK(card->ok && card->width == (turned ? 2u : 6u));
      }
  }
  {  // A photo longer than any card: its thumbnail is the middle, at its own sharpness.
    const std::wstring dir = fresh(root), photo = dir + L"\\larga.png";
    Upright tall = plain(40, 2000, 255, 0, 0);
    for (size_t y = 990; y < 1010; y++) std::fill_n(reinterpret_cast<uint32_t*>(tall.bgra.data()) + y * 40, 40, kGreen);
    CHECK(saveCopy(L"nada", tall, photo).empty());
    std::unique_ptr<Decoded> card(decodeThumb(photo, 360));
    CHECK(card->ok && card->width == 40 && card->height == 80);
    CHECK(card->ok && pixelOf(card->frames[0], 40, 5, 40) == kGreen && pixelOf(card->frames[0], 40, 5, 5) == kRed);
    CHECK(saveCopy(L"nada", plain(2000, 40, 1, 2, 3), photo).empty());
    card.reset(decodeThumb(photo, 20));
    CHECK(card->ok && card->width == 52 && card->height == 20);
  }
}

// What Direct2D is given of a drawing.
void drawings() {
  auto svg = [](const std::string& inside) { return "<svg xmlns=\"http://www.w3.org/2000/svg\">" + inside + "</svg>"; };
  auto drawn = [&](const std::string& inside) { return plainSvg(svg(inside), 100, 100); };
  auto has = [&](const std::string& inside, const char* what) {
    return drawn(inside).text.find(what) != std::string::npos;
  };
  // One with nothing to change stays as it is, and so does one that is not well formed.
  for (const char* same :
       {"<rect width=\"5\" fill=\"red\"/>", "<g><rect></g>", "<style>.a{fill:red}</style><rect class='a'"})
    CHECK(drawn(same).text == svg(same) && drawn(same).exact);
  // The cascade: the more precise rule, then the later one, then the element's own style, and !important.
  CHECK(has("<style>.a{fill:#111}rect{fill:#222}</style><rect class='b a'/>", "fill:#111;"));
  CHECK(has("<style>.a{fill:#111}.b{fill:#222}</style><rect class='b a'/>", "fill:#222;"));
  CHECK(has("<style>#x{fill:#111}.a,.b{fill:#222}</style><rect id='x' class='a'/>", "fill:#111;"));
  CHECK(has("<style>.a{fill:#111}</style><rect class='a' style='fill:#333'/>", "fill:#333;"));
  CHECK(has("<style>.a{fill:#111 !important}</style><rect class='a' style='fill:#333'/>", "fill:#111;"));
  CHECK(has("<style>g > rect{fill:#111} g g rect{stroke:#222}</style><g><rect/></g>", "fill:#111;"));
  CHECK(!has("<style>g > rect{fill:#111}</style><g><a><rect/></a></g>", "fill:#111;"));
  CHECK(!has("<style>@media print{rect{fill:#111}} rect:hover{fill:#222}</style><rect/>", "fill"));
  CHECK(!has("<style>.a{fill:#111}</style><rect class='ab'/>", "fill"));
  // Colors Direct2D does not know.
  CHECK(has("<rect fill='rgba(255, 0, 0, .5)'/>", "fill:#ff0000;fill-opacity:0.5;"));
  CHECK(has("<rect fill='hsl(120, 100%, 50%)'/>", "fill:#00ff00;"));
  CHECK(has("<rect style='fill:#ff000080' fill-opacity='.5'/>", "fill:#ff0000;fill-opacity:0.251;"));
  CHECK(has("<rect style=\"fill:url('#g')\"/>", "fill:url(#g);"));
  // A text is its letters' outlines; spaces alone, and one of no size, are nothing.
  CHECK(has("<text x='5' y='20'>Hola</text>", "<path") && !has("<text x='5'>Hola</text>", "<text"));
  CHECK(!has("<text> </text>", "<path") && !has("<text font-size='0'>Hola</text>", "<path"));
  CHECK(has("<text>a<tspan fill='red'>b</tspan></text>", "fill:red;"));
  // A gradient fades with a group around it, and that with something else inside.
  CHECK(has("<g><rect id='r' fill='url(#g)' opacity='.5'/></g>",
            "<g><g id=\"r\" opacity=\"0.5\"><g/><rect fill=\"url(#g)\"/></g></g>"));
  CHECK(has("<g fill='url(#g)'><rect fill-opacity='.5'><title/></rect></g>", "<g opacity=\"0.5\"><g/><rect"));
  CHECK(has("<g fill='url(#g)'><rect fill-opacity='.5'><title/></rect></g>", "</rect></g></g>"));
  CHECK(!has("<rect fill='url(#g)'/><rect fill='red' opacity='.5'/>", "<g"));
  CHECK(!drawn("<rect fill='url(#g)' stroke='red' fill-opacity='.5'/>").exact);
  CHECK(!has("<clipPath><text transform='scale(2)'>a</text></clipPath>", "<g"));
  CHECK(!has("<clipPath><text fill='url(#g)' fill-opacity='.5'>a</text></clipPath>", "<g"));
  CHECK(has("<text fill='url(#g)' fill-opacity='.5'>a</text>", "<g opacity=\"0.5\"><g/><path"));
  CHECK(has("<clipPath><text transform='scale(2)'>a</text></clipPath>", "<path transform=\"scale(2)\""));
  // What it does not draw is told.
  for (const char* undrawn :
       {"<rect mask='url(#m)'/>", "<rect style='filter:url(#f)'/>", "<pattern id='p'/><rect fill='url(#p)'/>",
        "<symbol id='s'/><use href='#s'/>", "<image href='otra.png'/>", "<rect style='transform:rotate(9deg)'/>",
        "<text><textPath href='#c'>Hola</textPath></text>", "<foreignObject/>"})
    CHECK(!drawn(undrawn).exact);
  CHECK(drawn("<image href='data:image/png;base64,AA'/><rect mask='none' transform='scale(2)'/>").exact);
  CHECK(drawn("<switch><foreignObject/><rect/></switch>").exact);
}

int writeThumb(const std::wstring& photo, const std::wstring& dest, UINT side) {
  std::unique_ptr<Decoded> d(decodeThumb(photo, side));
  if (!d->ok) return fail(L"no thumbnail");
  printf("%ux%u%s\n", d->width, d->height, d->svgExact ? "" : ", not all of it");
  const std::wstring error = saveCopy(L"nada", straight(*d, 0), dest);
  return error.empty() ? 0 : fail(error);
}

int writeFrames(const std::wstring& photo, const std::wstring& folder, size_t count) {
  auto d = decodedOf(photo);
  if (!d->ok) return fail(d->error);
  printf("%ux%u, %zu frames, orientation %d\n", d->width, d->height, d->frames.size(), d->orientation);
  std::unique_ptr<Reel> reel;
  if (d->streamed) reel = std::make_unique<Reel>(nullptr, photo, std::make_shared<PhotoCard>());
  size_t written = 0;
  while (d) {
    for (size_t i = 0; i < d->frames.size(); i++, written++) {
      printf("%d ", d->delays[i]);
      const std::wstring dest = folder + L"\\" + std::to_wstring(written) + L".png";
      if (const std::wstring error = saveCopy(L"nada", straight(*d, i), dest); !error.empty()) return fail(error);
    }
    d = reel && written < count ? nextOf(*reel) : nullptr;
  }
  printf("\n");
  return 0;
}

}  // namespace

// --- How the viewer writes a file's size, in both languages --------------------------------------

void sizes() {
  constexpr uint64_t kKB = 1024, kMB = 1024 * kKB, kGB = 1024 * kMB;
  say::language = Language::Spanish;
  CHECK(formatSize(0) == L"0 KB");
  CHECK(formatSize(28 * kKB + 100) == L"28 KB");
  CHECK(formatSize(kMB) == L"1,0 MB");
  CHECK(formatSize(46 * kMB / 10) == L"4,6 MB");
  CHECK(formatSize(1000 * kMB) == L"1000,0 MB");
  CHECK(formatSize(kGB) == L"1,0 GB");
  CHECK(formatSize(3 * kGB / 2) == L"1,5 GB");
  say::language = Language::English;
  CHECK(formatSize(46 * kMB / 10) == L"4.6 MB");
  CHECK(formatSize(3 * kGB / 2) == L"1.5 GB");
}

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  SetConsoleOutputCP(CP_UTF8);
  std::vector<std::wstring> a(argv + 1, argv + argc);
  if (a.size() == 2 && a[0] == L"test") {
    arithmetic();
    drawing();
    field();
    sizes();
    texts();
    files(a[1]);
    folders(a[1]);
    libraryFile(a[1]);
    pictures(a[1]);
    drawings();
    Reel::waitAll();
    printf("%d checks, %d failed\n", gChecked, gFailed);
    return gFailed ? 1 : 0;
  }
  if (a.size() == 2 && a[0] == L"restore") {
    const std::wstring error = restore(a[1]);
    return error.empty() ? 0 : fail(error);
  }
  if (a.size() >= 3 && a[0] == L"thumb") return writeThumb(a[1], a[2], a.size() > 3 ? UINT(_wtoi(a[3].c_str())) : 360);
  if (a.size() >= 3 && a[0] == L"frames")
    return writeFrames(a[1], a[2], a.size() > 3 ? size_t(_wtoi(a[3].c_str())) : 1);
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
