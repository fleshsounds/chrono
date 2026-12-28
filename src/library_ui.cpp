// The library's menus, albums and folders, the text field an album's name is typed in, its
// dialogs and its notices (Chrono 1's ContextMenu, AlbumDialog and Library.svelte). Drawing is in
// library_draw.cpp.
#include "library.h"

#include "actions.h"
#include "edit_files.h"
#include "library_look.h"

#include <shellapi.h>

namespace {

constexpr UINT kToastMs = 2800;  // a notice that is not busy goes after this
// The dialogs drawn ahead of time (warmDialogs): Ajustes' three pages, "Acerca de" and the shortcuts.
constexpr int kWarmDialogs = 5, kWarmAbout = 3;
constexpr UINT kWarmRetryMs = 400, kWarmNextMs = 150;
constexpr DWORD kInputQuietMs = 350;  // the user's own input this recent makes it wait,
constexpr int kMostWaits = 20;        // but only so many times in a row

std::wstring trim(const std::wstring& s) {
  const size_t a = s.find_first_not_of(L" \t\r\n");
  if (a == std::wstring::npos) return L"";
  return s.substr(a, s.find_last_not_of(L" \t\r\n") - a + 1);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Menus

void Library::openMenu(std::vector<MenuItem> items, float x, float y, bool end, Hot owner) {
  hideTip();
  menu_.show(gfx_, std::move(items), x, y, end, int(owner));
  dirty_ = true;
}

void Library::closeMenu() {
  if (!menu_.isOpen()) return;
  KillTimer(hwnd_, kTimerMenu);
  menu_.close();
  dirty_ = true;
}

void Library::openSortMenu(Hot owner) {
  RectF button;
  for (auto& r : regions_)
    if (r.id.kind == owner) button = r.r;
  std::vector<MenuItem> items;
  if (owner == Hot::Sort) {
    static const wchar_t* orders[] = {L"", L"name", L"size", L"type"};
    const std::wstring now = orderOf(selected_);
    for (int i = 0; i < 4; i++) {
      MenuItem it{orderName(orders[i])};
      it.checked = now == orders[i];
      const std::wstring order = orders[i];
      it.action = [this, order] { setOrder(order); };
      items.push_back(std::move(it));
    }
  } else {
    const wchar_t* labels[] = {say::smallSize(), say::mediumSize(), say::largeSize()};
    static const wchar_t* sizes[] = {L"small", L"medium", L"large"};
    for (int i = 0; i < 3; i++) {
      MenuItem it{labels[i]};
      it.checked = store().thumbs == sizes[i];
      const std::wstring size = sizes[i];
      it.action = [this, size] { setThumbs(size); };
      items.push_back(std::move(it));
    }
  }
  openMenu(std::move(items), button.right(), button.bottom() + 6, true, owner);
}

std::vector<MenuItem> Library::cardItems(int card) {
  std::vector<MenuItem> items;
  const Entry file = cards_[card].file;
  const std::wstring path = file.path;
  auto at = [this](const std::wstring& p) {
    for (size_t i = 0; i < cards_.size(); i++)
      if (cards_[i].file.path == p) return int(i);
    return -1;
  };
  auto run = [this](std::wstring error) {
    if (!error.empty()) showError(error);
  };
  // Chrono 1's order: copying, then saving and handing to Windows, then the library's own, and
  // other programs last.
  // Copying, saving, resizing, printing and the wallpaper are for photos; a video keeps the rest.
  const bool photo = !isVideo(file.ext);
  if (photo)
    items.push_back({say::copyPicture(), "copy", false, false, -1, {}, [this, path] {
                       notify(say::copyingPicture(), true);
                       actions::copyImage(hwnd_, path);
                     }, L"Ctrl+C"});
  items.push_back({say::copyPath(), "link", false, false, -1, {}, [this, path, run] {
                     const std::wstring error = actions::copyPath(hwnd_, path);
                     if (error.empty()) notify(say::pathCopied());
                     run(error);
                   }, say::ctrlShiftC()});
  if (photo)
    items.push_back({say::saveAsMore(), "save", true, false, -1, {}, [this, path] { actions::saveAs(hwnd_, path, 0); }, L"Ctrl+S"});
  if (actions::decodable(file.ext))
    items.push_back({say::resizeMore(), "scaling", false, false, -1, {}, [this, path] { openResize(path); }});
  // Editar, as in the viewer's menu: the photo opens with the editor out.
  if (photo && edit::editable(file.ext))
    items.push_back({say::edit(), "pencil", false, false, -1, {}, [this, path, at] {
                       const int card = at(path);
                       if (card < 0 || !onEdit) return;
                       sound(Cue::Click);
                       onEdit(cards_[card].file);
                     }, L"E"});
  if (photo)
    items.push_back({say::printMore(), "printer", false, false, -1, {}, [path, run] { run(actions::print(path)); }, L"Ctrl+P"});
  // The photo opens with the wallpaper's frame out, to pick the part that becomes the wallpaper.
  if (photo && actions::wallpaperable(file.ext))
    items.push_back({say::setWallpaperMore(), "wallpaper", false, false, -1, {}, [this, path, at] {
                       const int card = at(path);
                       if (card < 0 || !onWallpaper) return;
                       sound(Cue::Click);
                       onWallpaper(cards_[card].file);
                     }});
  const bool favorite = store().favorite(path);
  items.push_back({favorite ? say::removeFavorite() : say::addFavorite(), "heart", true, false, -1, {},
                   [this, path, at] { toggleFavorite(at(path)); }});
  // "Agregar al álbum": a check marks the albums that hold it, and picking one puts it in or
  // takes it out.
  MenuItem albums{say::addToAlbum(), "images"};
  for (auto& a : store().albums) {
    MenuItem it{a.name};
    it.checked = std::find(a.paths.begin(), a.paths.end(), path) != a.paths.end();
    const std::wstring id = a.id;
    it.action = [this, id, path] { toggleAlbum(id, path); };
    albums.items.push_back(std::move(it));
  }
  albums.items.push_back({say::newAlbumMore(), "plus", !store().albums.empty(), false, -1, {},
                          [this, path] { newAlbum({path}); }});
  items.push_back(std::move(albums));
  if (selected_.kind == TabKind::Recent || selected_.kind == TabKind::Album)
    items.push_back({selected_.kind == TabKind::Album ? say::removeFromAlbum() : say::removeFromRecent(), "x", false, false,
                     -1, {}, [this, path, at] { takeOut(at(path)); }});
  items.push_back({say::openWith(), "app_window", true, false, -1, {}, [path, run] { run(actions::openWith(path)); }});
  items.push_back({say::showInFolder(), "folder_open", false, false, -1, {}, [this, path] { showInFolder(path); }});
  return items;
}

std::vector<MenuItem> Library::photoMenu(int card) {
  if (cards_[card].chosen && chosenCards().size() > 1) return chosenItems();
  clearChosen();
  return cardItems(card);
}

// The marked photos' menu: what can be done to several at once.
std::vector<MenuItem> Library::chosenItems() {
  std::vector<MenuItem> items;
  std::vector<std::wstring> paths;
  bool photos = true;
  for (int i : chosenCards()) {
    paths.push_back(cards_[i].file.path);
    photos = photos && !isVideo(cards_[i].file.ext);
  }
  if (paths.size() == 2 && photos)
    items.push_back({say::compare(), "square_split_horizontal", false, false, -1, {}, [this] { compareChosen(); }, L"V"});
  const bool favorites = std::all_of(paths.begin(), paths.end(), [](auto& p) { return store().favorite(p); });
  items.push_back({favorites ? say::removeFavorite() : say::addFavorite(), "heart", !items.empty(), false, -1, {},
                   [this, paths, favorites] {
                     for (auto& p : paths) store().setFavorite(p, !favorites);
                     keepKnown(paths);
                     save();
                     sound(favorites ? Cue::Unfavorite : Cue::Favorite);
                     if (favorites && selected_.kind == TabKind::Favorites) takeOutAll(paths);
                     dirty_ = true;
                   }});
  // "Agregar al álbum": a check marks the albums that hold them all.
  MenuItem albums{say::addToAlbum(), "images"};
  for (auto& a : store().albums) {
    MenuItem it{a.name};
    const bool inside = std::all_of(paths.begin(), paths.end(), [&](auto& p) {
      return std::find(a.paths.begin(), a.paths.end(), p) != a.paths.end();
    });
    it.checked = inside;
    const std::wstring id = a.id, name = a.name;
    it.action = [this, id, name, paths, inside] {
      if (inside && selected_.kind == TabKind::Album && selected_.id == id) {
        takeOutAll(paths);
        return;
      }
      if (inside)
        for (auto& p : paths) store().removeFromAlbum(id, p);
      else store().addToAlbum(id, paths);
      keepKnown(paths);
      changed();
      notify(say::with(inside ? say::allOutOfAlbum : say::allInAlbum, name));
    };
    albums.items.push_back(std::move(it));
  }
  albums.items.push_back({say::newAlbumMore(), "plus", !store().albums.empty(), false, -1, {}, [this, paths] { newAlbum(paths); }});
  items.push_back(std::move(albums));
  if (selected_.kind == TabKind::Recent || selected_.kind == TabKind::Album)
    items.push_back({selected_.kind == TabKind::Album ? say::removeFromAlbum() : say::removeFromRecent(), "x", false, false,
                     -1, {}, [this, paths] { takeOutAll(paths); }});
  items.push_back({say::unmark(), "circle_check", true, false, -1, {}, [this] { clearChosen(); }, L"Esc"});
  return items;
}

void Library::onAction(ActionDone* raw) {
  std::unique_ptr<ActionDone> done(raw);
  if (!done->error.empty()) {
    // Errors go to the banner, and a busy notice goes.
    if (toastBusy_) toastShown_ = toastBusy_ = false;
    showError(done->error);
  } else if (!done->done.empty()) {
    notify(done->done);
  }
  dirty_ = true;
}

void Library::onStore(StoreNews news) {
  if (news == StoreNews::Read) {
    // The bar, the section and the photos start again from what the file holds.
    store().catchUp();
    if (store().unread()) return;
    barPress_.reset();
    dropCarried(true);
    initBar();
    applySettings();
    if (selected_.kind == TabKind::Recent) openStartTab();
    refresh();
  }
  tellStore();
}

// The banner says what is wrong with library.json, once, and goes when it no longer is.
void Library::tellStore() {
  if (aside_) return;
  const std::wstring notice = store().notice();
  if (notice == storeNotice_) return;
  if (error_ == storeNotice_) error_.clear();
  storeNotice_ = store().told = notice;
  if (!notice.empty()) showError(notice);
  dirty_ = true;
}

void Library::openResize(const std::wstring& path) {
  UINT w = 0, h = 0;
  std::wstring error;
  if (!actions::imageSize(path, w, h, error)) {
    showError(error);
    return;
  }
  openDialog(DialogKind::Resize);
  dialog_.path = path;
  dialog_.width = w;
  dialog_.height = h;
  dialog_.field.text = std::to_wstring(std::max<UINT>(1, UINT(std::lround(w / 2.0))));
  dialog_.field.all();
  dialog_.field.digits = true;
  dialog_.field.limit = 6;
}

void Library::contextMenu(float x, float y) {
  if (dialog_.kind != DialogKind::None) return;
  layout();
  const HotId id = hitAt(x, y);
  if (id.kind == Hot::Card || id.kind == Hot::CardAction) {
    if (id.a >= 0 && id.a < int(cards_.size())) openMenu(photoMenu(id.a), x, y, false);
    return;
  }
  if (id.kind != Hot::Tab || id.a < 0 || id.a >= int(barRows_.size())) return;
  const Tab tab = barRows_[id.a].tab;
  if (tab.kind == TabKind::Album) {
    const std::wstring album = tab.id;
    openMenu({{say::rename(), "pencil", false, false, -1, {}, [this, album] { renameAlbum(album); }},
              {say::deleteAlbum(), "trash", false, false, -1, {},
               [this, album] { openDialog(DialogKind::Delete, album); }}},
             x, y, false);
  } else if (tab.kind == TabKind::Folder) {
    // Taking a folder out only takes it out of the bar, and adding it back takes two clicks, so
    // unlike an album it asks nothing.
    const std::wstring folder = tab.id;
    openMenu({{say::openInExplorer(), "folder_open", false, false, -1, {},
               [folder] {
                 if (!actions::gDry) ShellExecuteW(nullptr, L"open", plainPath(folder).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }},
              {say::removeFromChrono(), "x", false, false, -1, {}, [this, folder] { removeFolder(folder); }}},
             x, y, false);
  }
}

// ---------------------------------------------------------------------------------------------
// Albums and folders

void Library::changed() {
  if (error_ != storeNotice_) error_.clear();
  save();
  refresh();
  dirty_ = true;
}

void Library::showError(const std::wstring& text) {
  sound(Cue::Error);
  error_ = text;
  dirty_ = true;
}

void Library::notify(const std::wstring& text, bool busy) {
  // As in Chrono 1 it shows and goes with no motion; a busy one stays until the next.
  toast_ = text;
  toastShown_ = true;
  toastBusy_ = busy;
  KillTimer(hwnd_, kTimerToast);
  if (!busy) SetTimer(hwnd_, kTimerToast, kToastMs, nullptr);
  // The pointer waits with it, without waiting for the mouse to move.
  POINT at;
  if (GetCursorPos(&at) && WindowFromPoint(at) == hwnd_) updateCursor();
  dirty_ = true;
}

void Library::newAlbum(const std::vector<std::wstring>& paths) {
  // In its row of the bar, or in a dialog while the bar holds only icons (or for a photo).
  if (!paths.empty() || barIconsOnly() || barHidden_) {
    openDialog(DialogKind::Name, L"", paths);
    return;
  }
  edit_ = {};
  edit_.active = true;
  edit_.field.typed = now();
  layoutBar();
  revealBar({Hot::EditField});
  dirty_ = true;
}

void Library::renameAlbum(const std::wstring& id) {
  const Album* a = store().album(id);
  if (!a) return;
  if (barIconsOnly() || barHidden_) {
    openDialog(DialogKind::Name, id);
    return;
  }
  edit_ = {};
  edit_.active = true;
  edit_.id = id;
  edit_.field.text = a->name;
  edit_.field.all();
  edit_.field.typed = now();
  layoutBar();
  revealBar({Hot::EditField});
  dirty_ = true;
}

// Leaving the field keeps the name, as in Explorer; Escape drops it. A name that is refused
// stays in the field, selected, to fix it or drop it.
void Library::commitEdit() {
  if (!edit_.active) return;
  const std::wstring name = trim(edit_.field.text);
  const Album* before = edit_.id.empty() ? nullptr : store().album(edit_.id);
  if (name.empty() || (before && before->name == name)) {
    cancelEdit();
    return;
  }
  std::wstring id = edit_.id;
  const std::wstring problem = id.empty() ? store().createAlbum(name, {}, id) : store().renameAlbum(id, name);
  if (!problem.empty()) {
    showError(problem);
    edit_.field.all();
    edit_.field.typed = now();
    return;
  }
  const bool created = edit_.id.empty();
  edit_ = {};
  changed();
  if (created) {
    pick({TabKind::Album, id});
    followTab();
  }
}

void Library::cancelEdit() {
  edit_ = {};
  dirty_ = true;
}

void Library::toggleAlbum(const std::wstring& id, const std::wstring& path) {
  const Album* a = store().album(id);
  if (!a) return;
  const bool inside = std::find(a->paths.begin(), a->paths.end(), path) != a->paths.end();
  // Unchecking the album on show takes the photo out as "Quitar del álbum" does.
  if (inside && selected_.kind == TabKind::Album && selected_.id == id) {
    for (size_t i = 0; i < cards_.size(); i++)
      if (cards_[i].file.path == path) {
        takeOut(int(i));
        return;
      }
  }
  const std::wstring name = a->name;
  if (inside) store().removeFromAlbum(id, path);
  else store().addToAlbum(id, {path});
  keepKnown({path});
  changed();
  notify(say::with(inside ? say::nowOutOfAlbum : say::nowInAlbum, name));
}

void Library::deleteAlbum(const std::wstring& id) {
  store().deleteAlbum(id);
  sound(Cue::Remove);
  if (selected_.kind == TabKind::Album && selected_.id == id) pick({});
  indicatorReady_ = false;
  changed();
  keepKeysOnTab();
}

void Library::removeFolder(const std::wstring& path) {
  store().removeFolder(path);
  sound(Cue::Remove);
  if (selected_.kind == TabKind::Folder && selected_.id == path) pick({});
  indicatorReady_ = false;
  changed();
  keepKeysOnTab();
}

// ---------------------------------------------------------------------------------------------
// Dialogs

void Library::openDialog(DialogKind kind, const std::wstring& albumId, const std::vector<std::wstring>& paths) {
  closeMenu();
  hideTip();
  if (edit_.active) cancelEdit();
  dialog_ = {};
  dialog_.kind = kind;
  about_.leave = -10;  // (one that was leaving gives its place)
  dialog_.albumId = albumId;
  dialog_.paths = paths;
  if (const Album* a = albumId.empty() ? nullptr : store().album(albumId)) {
    dialog_.field.text = a->name;
    dialog_.field.all();
  }
  dialog_.field.typed = now();
  dialog_.field.pad = 10;
  dialog_.in.play(0, 1, 0.45, kSpring);
  // The keys start on its field, else its first control; the focus shows when it was opened from
  // the keys.
  dialog_.focus = kind == DialogKind::Delete ? HotId{Hot::DialogCancel}
                  : kind == DialogKind::Help || kind == DialogKind::About ? HotId{Hot::DialogClose}
                                                                          : HotId{Hot::DialogField};
  dialog_.keys = focus_.kind != Hot::None;
  hot_ = pressed_ = {};
  hoverCard_ = -1;
  dirty_ = true;
}

// A dialog's texts, icons and shadows are made the first time it is drawn, which took the first frame
// of Ajustes 35 ms (two frames lost as it popped in), and each of its pages 15 more. So each is drawn
// once ahead of time for no one to see, in a still moment after the library is up and again when
// the theme changes: one at a time, since each takes that long.
void Library::warmDialogs() {
  KillTimer(hwnd_, kTimerWarm);
  if (warm_ >= kWarmDialogs || !hwnd_) return;
  const double t = now();
  bool busy = !visible() || dialog_.kind != DialogKind::None || aboutUp(t) || menu_.isOpen() || intro_.up || carry_ || barPress_ ||
              barMove_ != BarMove::None || edit_.active || pressed_.kind != Hot::None || scrollDrag_ ||
              scrollTween_.active(t);  // (each one takes two frames or three, which a scroll would show)
  // Not under a viewer, where a photo may be flying to or from its card, nor behind another program.
  if (!offscreen_ && GetForegroundWindow() != hwnd_) busy = true;
  // The user's hand comes first, for a few seconds: then it goes ahead all the same.
  LASTINPUTINFO last{sizeof last};
  if (!busy && !offscreen_ && warmWaited_ < kMostWaits && GetLastInputInfo(&last) &&
      GetTickCount() - last.dwTime < kInputQuietMs) {
    warmWaited_++;
    busy = true;
  }
  if (busy || !gfx_.beginFrame()) {
    SetTimer(hwnd_, kTimerWarm, kWarmRetryMs, nullptr);
    return;
  }
  Dialog dialog = std::move(dialog_);
  auto ajustes = std::move(ajustes_);
  const auto about = about_;
  const auto hovers = hovers_;
  dialog_ = {};
  gfx_.beginScene();
  if (warm_ == kWarmAbout) {
    dialog_.kind = DialogKind::About;
    about_ = {};
    about_.at = t - 5;
    drawAbout(t);
  } else {
    dialog_.kind = warm_ < kWarmAbout ? DialogKind::Settings : DialogKind::Help;
    dialog_.in.set(1);
    ajustes_ = {};
    ajustes_.page = std::min(warm_, 2);
    gfx_.endScene(true, 6, 1);
    drawDialog(t + 5);
  }
  gfx_.dropFrame();
  dialog_ = std::move(dialog);
  ajustes_ = std::move(ajustes);
  about_ = about;
  hovers_ = hovers;
  layout();
  dirty_ = true;
  warmWaited_ = 0;
  if (++warm_ < kWarmDialogs) SetTimer(hwnd_, kTimerWarm, kWarmNextMs, nullptr);
}

void Library::closeDialog() {
  if (dialog_.kind == DialogKind::About && !gCalm) about_.leave = now();  // it shrinks a little and fades
  dialog_ = {};
  hot_ = pressed_ = {};
  dirty_ = true;
  if (mouseX_ >= 0) mouseMove(mouseX_, mouseY_);
}

void Library::submitDialog() {
  if (dialog_.kind == DialogKind::Delete) {
    const std::wstring id = dialog_.albumId;
    closeDialog();
    deleteAlbum(id);
    return;
  }
  if (dialog_.kind == DialogKind::Resize) {
    const UINT width = resizeWidth();
    if (!width) return;
    // As in Chrono 1 it stays open until a place is chosen.
    if (actions::saveAs(hwnd_, dialog_.path, width)) closeDialog();
    return;
  }
  const std::wstring name = trim(dialog_.field.text);
  if (name.empty()) return;
  std::wstring id = dialog_.albumId;
  const bool created = id.empty();
  const std::wstring problem = created ? store().createAlbum(name, dialog_.paths, id) : store().renameAlbum(id, name);
  if (!problem.empty()) {
    // The name stays to fix it, with the reason under it.
    dialog_.problem = problem;
    sound(Cue::Error);
    dirty_ = true;
    return;
  }
  const std::vector<std::wstring> photos = dialog_.paths;
  closeDialog();
  keepKnown(photos);
  changed();
  if (created) {
    if (!photos.empty())
      notify(say::with(photos.size() > 1 ? say::allInAlbum : say::nowInAlbum, store().album(id)->name));
    pick({TabKind::Album, id});
    followTab();
  }
}

// The width typed in Cambiar tamaño, or 0 while it is no whole number from 1 to the photo's.
UINT Library::resizeWidth() const {
  const std::wstring& t = dialog_.field.text;
  if (t.empty() || t.size() > 6) return 0;
  const UINT w = UINT(_wtoi(t.c_str()));
  return w >= 1 && w <= dialog_.width ? w : 0;
}

std::wstring Library::dialogOk() const {
  switch (dialog_.kind) {
    case DialogKind::Delete: return say::deleteIt();
    case DialogKind::Resize: return say::saveMore();
    default: return dialog_.albumId.empty() ? say::create() : say::rename();
  }
}

std::wstring Library::resizeLine() const {
  return nameOf(dialog_.path) + L" · " + thousands(dialog_.width) + L" × " + thousands(dialog_.height) + L" px";
}

void Library::layoutDialog() {
  if (dialog_.kind == DialogKind::None) return;
  if (dialog_.kind == DialogKind::Settings) {
    layoutSettings();
    return;
  }
  if (dialog_.kind == DialogKind::About) {
    layoutAbout();
    dialog_.r = about_.r;
    return;
  }
  const float W = gfx_.widthDip(), H = gfx_.heightDip();
  if (dialog_.kind == DialogKind::Help) {
    // .modal: 420 px wide, at most the window's height less 48, scrolling inside.
    const float w = std::min(420.f, W - 48);
    const float full = helpHeight() + 60;
    const float h = std::min(full, H - 48);
    dialog_.content = std::max(0.f, full - h);
    dialog_.scroll = std::min(dialog_.scroll, dialog_.content);
    dialog_.r = {std::round((W - w) / 2), std::round((H - h) / 2), w, h};
    return;
  }
  const float w = std::min(360.f, W - 48);  // .modal.album-dialog, .modal.resize-dialog
  const float inner = w - 60;
  float h = 30 + 27 + 8;
  float fieldY = 0;
  if (dialog_.kind == DialogKind::Name) {
    fieldY = h + 16 + 6;
    h += 16 + 6 + 32 + 22;
    if (!dialog_.problem.empty()) h += -12 + textHeight(dialog_.problem, inner, 0) + 18;
  } else if (dialog_.kind == DialogKind::Resize) {
    // The photo's name and size, the three sizes, and "Ancho [  ] × alto px".
    h += textHeight(resizeLine(), inner, 0) + 16;
    dialog_.choice = {0, h, inner, 34};
    h += 34 + 14;
    fieldY = h;
    h += 32 + 22;
  } else {
    const Album* a = store().album(dialog_.albumId);
    const std::wstring text = say::with(say::deleteAlbumAsk, a ? a->name : L"");
    h += textHeight(text, inner, 0) + 16;
  }
  h += 34 + 30;
  dialog_.r = {std::round((W - w) / 2), std::round((H - h) / 2), w, h};
  const float x = dialog_.r.x + 30;
  if (dialog_.kind == DialogKind::Resize) {
    dialog_.choice.x = x;
    dialog_.choice.y += dialog_.r.y;
    const float label = gfx_.textWidth(say::width(), 12, Weight::Semibold);
    dialog_.field.box = {std::round(x + label + 8), dialog_.r.y + fieldY, 92, 32};
  } else {
    dialog_.field.box = {x, dialog_.r.y + fieldY, inner, 32};
  }
}

TextField* Library::activeField() {
  if (dialog_.kind == DialogKind::Name || dialog_.kind == DialogKind::Resize) return &dialog_.field;
  if (dialog_.kind == DialogKind::None && edit_.active) return &edit_.field;
  return nullptr;
}

// Measured from its layout, not baked: layout happens outside a frame, where nothing may draw.
float Library::textHeight(const std::wstring& s, float width, float lineHeight) {
  return std::ceil(gfx_.measure(s, 12, Weight::Regular, width, lineHeight).height);
}

float Library::bannerHeight() {
  if (error_.empty()) return 0;
  const RectF content = contentRect();
  const float w = content.w - padLeft() - padRight() - (overflow_ ? kScrollLane : 0) - 2 - 28 - 16 - 16;
  return 2 + 22 + std::max(16.f, textHeight(error_, std::max(40.f, w), 19.2f));
}
