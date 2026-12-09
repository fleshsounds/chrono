// The viewer's right-click menu, its notices and its dialogs (Cambiar tamaño, Nuevo álbum), with
// what they do: Chrono 1's Viewer.svelte, fileActions.ts and albums.ts. Drawn in viewer_draw.cpp.
#include "actions.h"
#include "store.h"
#include "viewer.h"

namespace {

std::wstring trim(const std::wstring& s) {
  const size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
  return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The menu

MenuItem Viewer::albumItem() {
  // "Agregar al álbum": a check marks the albums that hold it, and picking one puts it in or
  // takes it out.
  MenuItem albums{L"Agregar al álbum", "images"};
  for (auto& a : store().albums) {
    MenuItem it{a.name};
    it.checked = std::find(a.paths.begin(), a.paths.end(), current_.path) != a.paths.end();
    const std::wstring id = a.id;
    it.action = [this, id] { toggleAlbum(id); };
    albums.items.push_back(std::move(it));
  }
  albums.items.push_back({L"Nuevo álbum…", "plus", !store().albums.empty(), false, -1, {}, [this] { openNaming(); }});
  return albums;
}

std::vector<MenuItem> Viewer::menuItems() {
  if (video_) return videoItems();
  std::vector<MenuItem> items;
  const std::wstring ext = current_.ext;
  items.push_back({L"Copiar imagen", "copy", false, false, -1, {}, [this] { copyImage(); }, L"Ctrl+C"});
  items.push_back({L"Copiar ruta", "link", false, false, -1, {}, [this] { copyPath(); }, L"Ctrl+Mayús+C"});
  items.push_back({L"Guardar como…", "save", true, false, -1, {}, [this] { saveAs(); }, L"Ctrl+S"});
  if (actions::decodable(ext)) items.push_back({L"Cambiar tamaño…", "scaling", false, false, -1, {}, [this] { openResize(); }});
  if (canEdit() && !editor_) items.push_back({L"Editar", "pencil", false, false, -1, {}, [this] { startEditing(); }, L"E"});
  if (versus_.on || canCompare())
    items.push_back({versus_.on ? L"Dejar de comparar" : L"Comparar con la siguiente", "square_split_horizontal", false, false,
                     -1, {}, [this] { toggleCompare(); }, L"V"});
  if (hasOriginal_ && !editor_)
    items.push_back({L"Volver a la original", "undo_2", false, false, -1, {}, [this] {
                       // The photo it was asked about, since the one on show may change meanwhile.
                       ask(L"Volver a la original", L"La foto vuelve a ser como era antes de editarla en Chrono.",
                           {L"Cancelar", L"Volver a la original"}, 0, [this, path = current_.path](int answer) {
                             if (answer == 1) restoreOriginal(path);
                           });
                     }});
  items.push_back({L"Imprimir…", "printer", false, false, -1, {}, [this] { print(); }, L"Ctrl+P"});
  if (actions::wallpaperable(ext))
    items.push_back({L"Establecer como fondo de pantalla…", "wallpaper", false, false, -1, {},
                     [this] { startWallpaper(); }});
  items.push_back({playing_ ? L"Detener presentación" : L"Iniciar presentación", playing_ ? "pause" : "play", true,
                   files_.size() < 2, -1, {}, [this] { activate(Act::Slideshow); }, L"Espacio"});
  items.push_back({showInfo_ ? L"Ocultar información" : L"Información de la imagen", "info", false, false, -1, {},
                   [this] { activate(Act::Info); }, L"I"});
  items.push_back({store().favorite(current_.path) ? L"Quitar de favoritos" : L"Guardar en favoritos", "heart", false,
                   false, -1, {}, [this] { toggleFavorite(); }});
  items.push_back(albumItem());
  items.push_back({L"Abrir con…", "app_window", true, false, -1, {}, [this] {
                     const std::wstring error = actions::openWith(current_.path);
                     if (!error.empty()) notify(error, 1);
                   }});
  items.push_back({L"Mostrar en la carpeta", "folder_open", false, false, -1, {}, [this] { activate(Act::Reveal); }});
  return items;
}

void Viewer::openMenu(float x, float y) {
  if (wall_.on) return;  // the wallpaper's frame has its own bar
  hideTip();
  menuHotPanel_ = menuHotItem_ = menuDownPanel_ = menuDownItem_ = -1;
  menu_.show(gfx_, menuItems(), x, y, false);
  wake();
  dirty_ = true;
}

bool Viewer::menuMouse(UINT msg, float x, float y) {
  if (!menu_.isOpen()) return false;
  mouseX_ = x;
  mouseY_ = y;
  int panel = -1, item = -1;
  const bool on = menu_.hit(x, y, panel, item) && item >= 0;
  switch (msg) {
    case WM_LBUTTONDOWN:
      if (!menu_.contains(x, y)) {
        // A click outside only closes it.
        menu_.close();
        menuDownPanel_ = menuDownItem_ = -1;
        break;
      }
      menuDownPanel_ = on ? panel : -1;
      menuDownItem_ = on ? item : -1;
      break;
    case WM_MOUSEMOVE:
      if (on != (menuHotItem_ >= 0) || panel != menuHotPanel_ || item != menuHotItem_) {
        menuHotPanel_ = on ? panel : -1;
        menuHotItem_ = on ? item : -1;
        if (on)
          if (const UINT ms = menu_.rest(panel, item)) SetTimer(hwnd_, kTimerMenu, ms, nullptr);
      }
      break;
    case WM_LBUTTONUP: {
      const bool same = on && panel == menuDownPanel_ && item == menuDownItem_;
      menuDownPanel_ = menuDownItem_ = -1;
      if (same)
        if (auto action = menu_.click(gfx_, panel, item)) action();
      break;
    }
  }
  setCursor();
  dirty_ = true;
  return true;
}

bool Viewer::menuKey(WPARAM vk) {
  if (!menu_.isOpen()) return false;
  std::function<void()> action;
  menu_.key(gfx_, vk, action);
  if (action) action();
  dirty_ = true;
  return true;  // while it is open the menu has the keys
}

// ---------------------------------------------------------------------------------------------
// What the menu does

void Viewer::notify(const std::wstring& text, int kind) {
  // As in Chrono 1 it shows and goes with no motion; a busy one stays until the next.
  notice_ = text;
  noticeKind_ = kind;
  noticeShown_ = true;
  KillTimer(hwnd_, kTimerNotice);
  if (kind != 2) SetTimer(hwnd_, kTimerNotice, 2800, nullptr);
  // The pointer waits with it, without waiting for the mouse to move.
  POINT at;
  if (GetCursorPos(&at) && WindowFromPoint(at) == hwnd_) setCursor();
  dirty_ = true;
}

void Viewer::onAction(ActionDone* raw) {
  std::unique_ptr<ActionDone> done(raw);
  if (!done->error.empty()) notify(done->error, 1);
  else if (!done->done.empty()) notify(done->done, 0);
  else if (noticeKind_ == 2) noticeShown_ = false;
  wake();
}

void Viewer::copyImage() {
  if (!loaded_) return;
  // A large photo takes a moment to encode.
  notify(L"Copiando imagen…", 2);
  actions::copyImage(hwnd_, current_.path);
  wake();
}

void Viewer::copyPath() {
  const std::wstring error = actions::copyPath(hwnd_, current_.path);
  notify(error.empty() ? L"Ruta copiada." : error, error.empty() ? 0 : 1);
}

void Viewer::saveAs() {
  if (!loaded_) return;
  actions::saveAs(hwnd_, current_.path, 0);
}

void Viewer::print() {
  if (!loaded_) return;
  const std::wstring error = actions::print(current_.path);
  if (!error.empty()) notify(error, 1);
}

void Viewer::toggleFavorite() {
  const bool on = !store().favorite(current_.path);
  if (on) heartPop_.play(0, 1, 0.6, kLinear);
  store().setFavorite(current_.path, on);
  store().save();
  dirty_ = true;
}

void Viewer::toggleAlbum(const std::wstring& id) {
  Album* a = store().album(id);
  if (!a) return;
  const bool inside = std::find(a->paths.begin(), a->paths.end(), current_.path) != a->paths.end();
  const std::wstring name = a->name;
  if (inside) store().removeFromAlbum(id, current_.path);
  else store().addToAlbum(id, {current_.path});
  store().save();
  notify((inside ? L"Ya no está en «" : L"Ya está en «") + name + L"».");
}

// ---------------------------------------------------------------------------------------------
// Dialogs

void Viewer::openResize() {
  UINT w = 0, h = 0;
  std::wstring error;
  if (!actions::imageSize(current_.path, w, h, error)) {
    notify(error, 1);
    return;
  }
  dialog_ = Dialog{};
  dialog_.kind = DialogKind::Resize;
  dialog_.path = current_.path;
  dialog_.width = w;
  dialog_.height = h;
  dialog_.field.text = std::to_wstring(std::max<UINT>(1, UINT(std::lround(w / 2.0))));
  dialog_.field.all();
  dialog_.field.digits = true;
  dialog_.field.limit = 6;
  dialog_.field.pad = 10;
  dialog_.field.typed = now();
  dialog_.in.play(0, 1, 0.45, kSpring);
  hideTip();
  dirty_ = true;
}

void Viewer::openNaming() {
  setMini(false);  // the dialog needs its room
  dialog_ = Dialog{};
  dialog_.kind = DialogKind::Name;
  dialog_.path = current_.path;
  dialog_.field.pad = 10;
  dialog_.field.typed = now();
  dialog_.in.play(0, 1, 0.45, kSpring);
  hideTip();
  dirty_ = true;
}

void Viewer::closeDialog() {
  dialog_.kind = DialogKind::None;
  dirty_ = true;
}

UINT Viewer::resizeWidth() const {
  const std::wstring& t = dialog_.field.text;
  if (t.empty() || t.size() > 6) return 0;
  const UINT w = UINT(_wtoi(t.c_str()));
  return w >= 1 && w <= dialog_.width ? w : 0;
}

void Viewer::submitDialog() {
  if (dialog_.kind == DialogKind::Resize) {
    const UINT width = resizeWidth();
    // As in Chrono 1 it stays open until a place is chosen.
    if (width && actions::saveAs(hwnd_, dialog_.path, width)) closeDialog();
    return;
  }
  const std::wstring name = trim(dialog_.field.text);
  if (name.empty()) return;
  std::wstring id;
  const std::wstring problem = store().createAlbum(name, {dialog_.path}, id);
  if (!problem.empty()) {
    dialog_.problem = problem;
    dirty_ = true;
    return;
  }
  store().save();
  closeDialog();
  const Album* a = store().album(id);
  notify(L"Ya está en «" + (a ? a->name : name) + L"».");
}

void Viewer::layoutDialog() {
  if (dialog_.kind == DialogKind::None) return;
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  const float w = std::min(360.f, W - 48), inner = w - 60;  // .modal.album-dialog, .modal.resize-dialog
  auto height = [this](const std::wstring& s, float size, float width) {
    return std::ceil(gfx_.measure(s, size, Weight::Regular, width).height);
  };
  float h = 30 + 27 + 8, fieldY = 0;
  if (dialog_.kind == DialogKind::Name) {
    fieldY = h + 16 + 6;
    h += 16 + 6 + 32 + 22;
    if (!dialog_.problem.empty()) h += -12 + height(dialog_.problem, 12, inner) + 18;
  } else {
    h += height(nameOf(dialog_.path) + L" · " + thousands(dialog_.width) + L" × " + thousands(dialog_.height) + L" px", 12,
                inner) +
         16;
    dialog_.choice = {0, h, inner, 34};
    h += 34 + 14;
    fieldY = h;
    h += 32 + 22;
  }
  h += 34 + 30;
  RectF& r = dialog_.r;
  r = {std::round((W - w) / 2), std::round((H - h) / 2), w, h};
  const float x = r.x + 30;
  dialog_.close = {r.right() - 12 - 32, r.y + 12, 32, 32};
  if (dialog_.kind == DialogKind::Resize) {
    dialog_.choice.x = x;
    dialog_.choice.y += r.y;
    dialog_.field.box = {std::round(x + gfx_.textWidth(L"Ancho", 12, Weight::Semibold) + 8), r.y + fieldY, 92, 32};
  } else {
    dialog_.field.box = {x, r.y + fieldY, inner, 32};
  }
  const std::wstring ok = dialog_.kind == DialogKind::Resize ? L"Guardar…" : L"Crear";
  const float okW = std::ceil(16 * 2 + gfx_.textWidth(ok, 12, Weight::Semibold) + 2);
  const float cancelW = std::ceil(16 * 2 + gfx_.textWidth(L"Cancelar", 12, Weight::Semibold) + 2);
  const float by = r.bottom() - 30 - 34;
  dialog_.ok = {r.right() - 30 - okW, by, okW, 34};
  dialog_.cancel = {dialog_.ok.x - 8 - cancelW, by, cancelW, 34};
}

int Viewer::dialogHit(float x, float y) const {
  if (dialog_.close.contains(x, y)) return kDlgClose;
  if (dialog_.cancel.contains(x, y)) return kDlgCancel;
  if (dialog_.ok.contains(x, y)) return kDlgOk;
  if (dialog_.field.box.contains(x, y)) return kDlgField;
  if (dialog_.kind == DialogKind::Resize && dialog_.choice.contains(x, y)) {
    const float cw = (dialog_.choice.w - 8) / 3;
    const int i = std::min(2, std::max(0, int((x - dialog_.choice.x - 4) / cw)));
    return kDlgChoice0 + i;
  }
  return dialog_.r.contains(x, y) ? -1 : kDlgOutside;
}

bool Viewer::dialogMouse(UINT msg, float x, float y) {
  if (dialog_.kind == DialogKind::None) return false;
  if (dialog_.kind == DialogKind::Ask) return askMouse(msg, x, y);
  mouseX_ = x;
  mouseY_ = y;
  layoutDialog();
  TextField& f = dialog_.field;
  const int hit = dialogHit(x, y);
  switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      if (hit == kDlgField) {
        f.caret = fieldHit(gfx_, f, x);
        if (msg == WM_LBUTTONDBLCLK) {
          fieldWord(f, f.caret);
        } else {
          if (GetKeyState(VK_SHIFT) >= 0) f.anchor = f.caret;
          f.selecting = true;
          actions::holdMouse(hwnd_);
        }
        f.typed = now();
      }
      dialog_.down = hit;
      break;
    case WM_MOUSEMOVE:
      if (f.selecting) {
        f.caret = fieldHit(gfx_, f, x);
        f.typed = now();
      }
      dialog_.hot = hit;
      for (int i = 0; i < int(dialog_.hover.size()); i++) dialog_.hover[i].go(i == hit ? 1 : 0, 0.16, kLinear);
      break;
    case WM_LBUTTONUP: {
      if (f.selecting) {
        f.selecting = false;
        actions::freeMouse(hwnd_);
        break;
      }
      const int down = dialog_.down;
      dialog_.down = -1;
      if (down != hit) break;
      if (hit == kDlgClose || hit == kDlgCancel || hit == kDlgOutside) {
        closeDialog();
      } else if (hit == kDlgOk) {
        submitDialog();
      } else if (hit >= kDlgChoice0 && hit <= kDlgChoice2) {
        static const int presets[3] = {25, 50, 75};
        f.text = std::to_wstring(std::max<UINT>(1, UINT(std::lround(dialog_.width * presets[hit - kDlgChoice0] / 100.0))));
        f.all();
        f.typed = now();
      }
      break;
    }
  }
  setCursor();
  dirty_ = true;
  return true;
}

bool Viewer::dialogKey(WPARAM vk) {
  if (dialog_.kind == DialogKind::None) return false;
  if (dialog_.kind == DialogKind::Ask) return askKey(vk);
  // A dialog takes the keyboard: typing a width or a name must not zoom or change photos.
  if (vk == VK_ESCAPE) closeDialog();
  else if (vk == VK_RETURN) submitDialog();
  else if (fieldKey(dialog_.field, vk, hwnd_) && dialog_.kind == DialogKind::Name) dialog_.problem.clear();
  dirty_ = true;
  return true;
}

bool Viewer::uiBusy(double t) {
  if (menu_.animating(t) || dialog_.in.active(t)) return true;
  for (auto& h : dialog_.hover)
    if (h.active(t)) return true;
  if (noticeShown_ && noticeKind_ == 2 && !gCalm) return true;  // the spinner turns
  if (dialog_.kind != DialogKind::None && !gCalm) {
    // The caret blinks.
    const int phase = int((t - dialog_.field.typed) / 0.53);
    if (phase != caretPhase_) {
      caretPhase_ = phase;
      return true;
    }
  }
  return false;
}
