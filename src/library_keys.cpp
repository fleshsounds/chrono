// The library from the keyboard, as Chrono 1 has it (Library.svelte: gridKeys, barKeys, arrows):
// no Tab; the arrows reach the photos, the bar, the header, what sits above the photos and the
// controls of a dialog, each handing over to the next at its edges.
#include "library.h"

#include <shobjidl.h>

namespace {

bool arrow(WPARAM vk) { return vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN; }

}  // namespace

// ---------------------------------------------------------------------------------------------
// Where things are

RectF Library::rectOf(const HotId& id) const {
  // (Ajustes' own go by where they are, seen or not.)
  if (dialog_.kind == DialogKind::Settings) {
    const RectF r = settingRect(id);
    if (r.w > 0) return r;
  }
  for (auto& r : regions_)
    if (r.id == id) return r.r;
  return {};
}

// The heart, Mostrar en la carpeta, and Quitar in Recientes and albums.
int Library::cardButtons() const {
  return selected_.kind == TabKind::Recent || selected_.kind == TabKind::Album ? 3 : 2;
}

// The shortcuts the photo menu shows, taken from the menu itself so the two never differ.
bool Library::photoKey(const std::wstring& keys) {
  int at = keyedCard();
  if (at < 0 && !keysLead_) at = hoverCard_;
  if (at < 0 || at >= int(cards_.size())) return false;
  for (auto& item : cardItems(at))
    if (item.keys == keys && !item.disabled && item.action) {
      item.action();
      dirty_ = true;
      return true;
    }
  return false;
}

int Library::keyedCard() {
  if (keyPath_.empty()) return -1;
  for (size_t i = 0; i < cards_.size(); i++)
    if (cards_[i].file.path == keyPath_) {
      // The list may have changed under it: keep the focus on the same photo.
      if (focus_.kind == Hot::Card || focus_.kind == Hot::CardAction) focus_.a = int(i);
      return int(i);
    }
  keyPath_.clear();
  if (focus_.kind == Hot::Card || focus_.kind == Hot::CardAction) focus_ = {};
  return -1;
}

std::vector<HotId> Library::headerItems() const {
  std::vector<HotId> items;
  for (auto& r : regions_)
    if (r.id.kind == Hot::Toggle || r.id.kind == Hot::Logo || r.id.kind == Hot::Settings || r.id.kind == Hot::Help || (r.id.kind == Hot::HideBar && barHidden_))
      items.push_back(r.id);
  std::sort(items.begin(), items.end(), [this](const HotId& a, const HotId& b) { return rectOf(a).x < rectOf(b).x; });
  return items;
}

std::vector<HotId> Library::aboveItems() const {
  std::vector<HotId> items;
  for (auto& r : regions_) {
    const Hot k = r.id.kind;
    if ((k == Hot::Clear || k == Hot::AskCancel || k == Hot::AskClear || k == Hot::Sort || k == Hot::Size ||
         k == Hot::BannerClose) &&
        r.r.h > 4)
      items.push_back(r.id);
  }
  return items;
}

std::vector<HotId> Library::barItems() const {
  // In the bar's order, down to "Esconder barra" at its foot.
  std::vector<HotId> items;
  if (barHidden_) return items;
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab || r.id.kind == Hot::AddAlbum || r.id.kind == Hot::AddFolder) items.push_back(r.id);
  items.push_back({Hot::HideBar});
  return items;
}

std::vector<HotId> Library::dialogItems() const {
  std::vector<HotId> items;
  for (auto& r : regions_) {
    const Hot k = r.id.kind;
    if (k == Hot::DialogClose || k == Hot::DialogField || k == Hot::DialogChoice || k == Hot::DialogCancel ||
        k == Hot::DialogOk || k == Hot::AboutMute)
      items.push_back(r.id);
  }
  return items;
}

// The control beside `from` toward the arrow: on its row for ← and →, on the nearest row above or
// below for ↑ and ↓ (its marked choice, else the one closest across).
HotId Library::beside(const std::vector<HotId>& items, const HotId& from, WPARAM vk) const {
  struct Mid {
    HotId id;
    float x, y, h;
  };
  auto middle = [this](const HotId& id) {
    const RectF r = rectOf(id);
    return Mid{id, r.cx(), r.cy(), r.h};
  };
  const Mid a = middle(from);
  auto row = [](const Mid& p, const Mid& q) { return std::fabs(p.y - q.y) < std::max(p.h, q.h) / 2; };
  std::vector<Mid> others;
  for (auto& id : items)
    if (id != from) others.push_back(middle(id));
  auto nearest = [&](std::vector<Mid> list) {
    std::sort(list.begin(), list.end(), [&](const Mid& p, const Mid& q) { return std::fabs(p.x - a.x) < std::fabs(q.x - a.x); });
    return list.empty() ? HotId{} : list[0].id;
  };
  if (vk == VK_LEFT || vk == VK_RIGHT) {
    const float side = vk == VK_LEFT ? -1.f : 1.f;
    std::vector<Mid> line;
    for (auto& c : others)
      if (row(a, c) && (c.x - a.x) * side > 0) line.push_back(c);
    return nearest(line);
  }
  const float side = vk == VK_UP ? -1.f : 1.f;
  std::vector<Mid> ahead;
  for (auto& c : others)
    if (!row(a, c) && (c.y - a.y) * side > 0) ahead.push_back(c);
  if (ahead.empty()) return {};
  Mid next = ahead[0];
  for (auto& c : ahead)
    if (std::fabs(c.y - a.y) < std::fabs(next.y - a.y)) next = c;
  std::vector<Mid> line;
  for (auto& c : ahead)
    if (row(next, c)) line.push_back(c);
  // A row of choices lands on the one that is marked.
  for (auto& c : line)
    if (c.id.kind == Hot::DialogChoice && dialog_.kind == DialogKind::Resize) {
      const UINT w = resizeWidth();
      if (w && presetWidth(c.id.a) == w) return c.id;
    } else if (c.id.kind == Hot::SetOption && ajustes_.rows[c.id.a].value == c.id.b) {
      return c.id;
    }
  return nearest(line);
}

// Of `items`, the one whose middle is closest across to `from`'s.
HotId Library::closestAcross(const std::vector<HotId>& items, const RectF& from) const {
  HotId best;
  float d = 1e9f;
  for (auto& id : items) {
    const float dx = std::fabs(rectOf(id).cx() - from.cx());
    if (dx < d) d = dx, best = id;
  }
  return best;
}

// The header's button closest across.
HotId Library::overhead(const RectF& from) const { return closestAcross(headerItems(), from); }

// A list opened from the keys starts on its first item.
void Library::menuFromKeys() {
  if (!menu_.isOpen()) return;
  std::function<void()> none;
  menu_.key(gfx_, VK_HOME, none);
}

// ---------------------------------------------------------------------------------------------
// Moving the focus

void Library::focusOn(const HotId& id) {
  keyPath_.clear();
  focus_ = id;
  nudged_ = 0;
  hideTip();
  revealBar(id);
  // A tab is picked as it takes the focus.
  if (id.kind == Hot::Tab && id.a >= 0 && id.a < int(barRows_.size()) && !(barRows_[id.a].tab == selected_)) {
    const Tab tab = barRows_[id.a].tab;
    sound(Cue::Click);
    pick(tab);
    layout();
    for (size_t i = 0; i < barRows_.size(); i++)
      if (barRows_[i].id.kind == Hot::Tab && barRows_[i].tab == tab) focus_ = barRows_[i].id;
  }
  dirty_ = true;
}

void Library::focusCard(int at, KeyMode mode, int button) {
  if (at < 0 || at >= int(cards_.size())) return;
  keyPath_ = lastCard_ = cards_[at].file.path;
  keyMode_ = mode;
  focus_ = mode == KeyMode::Button ? HotId{Hot::CardAction, at, button} : HotId{Hot::Card, at};
  keysLead_ = true;
  hideTip();
  revealCard(at);
  dirty_ = true;
}

void Library::letGo() {
  // The keyboard's look goes; the arrows come back to this photo (`lastCard_`).
  if (focus_.kind == Hot::None && keyPath_.empty()) return;
  focus_ = {};
  keyPath_.clear();
  nudged_ = 0;
  dirty_ = true;
}

void Library::revealCard(int at) {
  // The first row brings what sits above the photos with it.
  if (topRow(at)) {
    scrollTo(0, true);
    return;
  }
  // Scrolled into view, as the browser does for the focus (with room for its lift and glow).
  const RectF content = contentRect();
  const float top = gridTop_ + cards_[at].y - (content.y + 0);
  const float y0 = top - 24, y1 = top + cards_[at].h + 24;
  const float target = float(scrollTween_.to);
  if (y0 < target) scrollTo(std::max(0.f, y0), true);
  else if (y1 > target + content.h) scrollTo(y1 - content.h, true);
}

bool Library::toGrid() {
  // Into the photos: the one that last had the focus, else the first on screen.
  if (cards_.empty() || !listed_) return false;
  int at = -1;
  for (size_t i = 0; i < cards_.size(); i++)
    if (cards_[i].file.path == lastCard_) at = int(i);
  if (at < 0) {
    const RectF content = contentRect();
    at = 0;
    for (size_t i = 0; i < cards_.size(); i++)
      if (gridTop_ - scroll_ + cards_[i].y + cards_[i].h > content.y) {
        at = int(i);
        break;
      }
  }
  focusCard(at);
  return true;
}

bool Library::barEntry() {
  // Into the bar: its tab on show, or the tab that brings a hidden bar back.
  if (barHidden_) {
    focusOn({Hot::HideBar});
    return true;
  }
  for (auto& r : barRows_)
    if (r.id.kind == Hot::Tab && r.tab == selected_) {
      focusOn(r.id);
      return true;
    }
  const auto items = barItems();
  if (items.empty()) return false;
  focusOn(items[0]);
  return true;
}

// ---------------------------------------------------------------------------------------------
// The keys

bool Library::keyDown(WPARAM vk, bool repeat) {
  layout();
  const bool ctrl = ctrlDown(), shift = GetKeyState(VK_SHIFT) < 0, alt = GetKeyState(VK_MENU) < 0;
  if (ctrl) {
    if (vk == 'O' && !repeat) pickFile();
    else if (!repeat && (vk == 'C' || vk == 'S' || vk == 'P'))
      photoKey(std::wstring(shift ? say::ctrlShift() : L"Ctrl+") + wchar_t(vk));
    else if (vk == VK_SPACE && !repeat) {
      // Marks the photo the keys or the mouse are on, along with the others.
      int at = keyedCard();
      if (at < 0 && !keysLead_) at = hoverCard_;
      choose(at, shift);
    } else if (vk == 'A' && !repeat) {
      chooseAll();
    }
    return true;
  }
  if (alt || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU) return false;
  if (vk == 'E' && !repeat && photoKey(L"E")) return true;
  if (vk == 'V' && !repeat && compareChosen()) return true;
  // Escape lets the marked photos go, once no photo is picked.
  if (vk == VK_ESCAPE && !(keyedCard() >= 0 && keyMode_ != KeyMode::On) && clearChosen()) return true;
  // The menu key or Mayús F10: the menu of the photo, or of the album or folder, the keys are on.
  if (vk == VK_APPS || (vk == VK_F10 && shift)) {
    const int at = keyedCard();
    if (at >= 0) {
      const RectF r = rectOf({Hot::Card, at});
      openMenu(photoMenu(at), r.x + 24, r.y + 24, false, Hot::Card);
    } else if (focus_.kind == Hot::Tab) {
      const RectF r = rectOf(focus_);
      contextMenu(r.x + 24, r.cy());
    }
    menuFromKeys();
    dirty_ = true;
    return true;
  }
  // An arrow with no picked photo starts from what the mouse touched since the last key.
  keysLead_ = keysLead_ || arrow(vk);
  if (arrow(vk) && (keyPath_.empty() || keyMode_ == KeyMode::On)) {
    if (!touchedPath_.empty() && touchedPath_ != keyPath_) {
      for (size_t i = 0; i < cards_.size(); i++)
        if (cards_[i].file.path == touchedPath_) focusCard(int(i));
    } else if (touched_.kind != Hot::None && touched_ != focus_) {
      for (auto& r : regions_)
        if (r.id == touched_) focusOn(touched_);
    }
  }
  touched_ = {};
  touchedPath_.clear();
  if (keyedCard() >= 0) return gridKey(vk, repeat);
  if (focus_.kind != Hot::None) return controlKey(vk);
  // Nothing has the keys yet: the photos first, else the bar, else the header.
  if (arrow(vk)) {
    if (!toGrid() && !barEntry()) {
      const auto head = headerItems();
      if (!head.empty()) focusOn(head[0]);
    }
    return true;
  }
  return false;
}

bool Library::gridKey(WPARAM vk, bool repeat) {
  const int at = keyedCard();
  // A held arrow doesn't count as pressing it again.
  if (repeat && vk == nudged_) return true;
  const KeyPress key{vk, repeat, vk == nudged_};
  nudged_ = 0;
  const bool paging = vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT;
  if (keyMode_ == KeyMode::On || paging) return standingKey(at, key);
  if (vk == VK_ESCAPE) {
    focusCard(at);
    return true;
  }
  return keyMode_ == KeyMode::Picked ? pickedKey(at, key) : buttonKey(at, key);
}

// Going from one photo to another, or among a picked one's buttons, sounds as the mouse does; not
// the repeats of a held key.
void Library::keyBlip(const KeyPress& key) {
  if (!key.repeat) sound(Cue::Hover);
}

// Toward nothing to pick: the first press leans that way, the same arrow again goes on to the
// photo that way, standing on it, or stands on this one at the edge of the grid.
bool Library::nudge(int at, const KeyPress& key) {
  if (!key.again) {
    nudged_ = key.vk;
    if (!gCalm) {
      nudgePath_ = cards_[at].file.path;
      nudgeAt_ = now();
      nudgeX_ = key.vk == VK_LEFT ? -6.f : key.vk == VK_RIGHT ? 6.f : 0.f;
      nudgeY_ = key.vk == VK_UP ? -6.f : key.vk == VK_DOWN ? 6.f : 0.f;
    }
  } else if (const int to = cardToward(at, key.vk); to >= 0) {
    keyBlip(key);
    focusCard(to);
  } else {
    focusCard(at);
  }
  dirty_ = true;
  return true;
}

// A picked photo: Enter opens it; → goes to its first button; ↑ ↓ ← have nothing to pick.
bool Library::pickedKey(int at, const KeyPress& key) {
  if (key.vk == VK_RETURN || key.vk == VK_SPACE) {
    if (key.repeat) return true;
    keyMode_ = KeyMode::On;
    focus_ = {Hot::Card, at};
    sound(Cue::Click);
    if (onOpen) onOpen(cards_[at].file);
    return true;
  }
  if (key.vk == VK_RIGHT) {
    keyBlip(key);
    focusCard(at, KeyMode::Button, 0);
    return true;
  }
  if (arrow(key.vk)) return nudge(at, key);
  return false;
}

// On a button: ↑ ↓ go between them and back to the photo past the first and the last, ← goes back
// to it, → has nothing to pick, and Enter and Espacio press it.
bool Library::buttonKey(int at, const KeyPress& key) {
  const WPARAM vk = key.vk;
  const int b = focus_.b, count = cardButtons();
  if (vk == VK_RIGHT) return nudge(at, key);
  if (vk == VK_RETURN || vk == VK_SPACE) {
    if (!key.repeat) activate(focus_);
    dirty_ = true;
    return true;
  }
  if (vk == VK_LEFT || vk == VK_UP || vk == VK_DOWN) {
    const int next = vk == VK_UP ? b - 1 : vk == VK_DOWN ? b + 1 : -1;
    keyBlip(key);
    if (vk != VK_LEFT && next >= 0 && next < count) focusCard(at, KeyMode::Button, next);
    else focusCard(at, KeyMode::Picked);
    return true;
  }
  return false;
}

// Standing on a photo: the arrows go to the photo that way, out to the bar from the first column
// and up above the photos from the first row; Enter picks it.
bool Library::standingKey(int at, const KeyPress& key) {
  const WPARAM vk = key.vk;
  if (GetKeyState(VK_SHIFT) < 0) return false;
  if (vk == VK_ESCAPE) return false;
  if (vk == VK_RETURN || vk == VK_SPACE) {
    if (!key.repeat) {
      sound(Cue::Click);
      focusCard(at, KeyMode::Picked);
    }
    return true;
  }
  if (vk == VK_LEFT && rowStart(at)) {
    barEntry();
    return true;
  }
  if (vk == VK_UP && topRow(at)) {
    const RectF from = rectOf({Hot::Card, at});
    // What sits above the photos closest across, else the header's.
    HotId best = closestAcross(aboveItems(), from);
    if (best.kind == Hot::None) best = overhead(from);
    if (best.kind != Hot::None) focusOn(best);
    return true;
  }
  const int n = int(cards_.size());
  int to = -2;
  switch (vk) {
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN: to = cardToward(at, vk); break;
    case VK_HOME: to = 0; break;
    case VK_END: to = n - 1; break;
    case VK_PRIOR: to = at - 1; break;
    case VK_NEXT: to = at + 1; break;
    default: return false;
  }
  if (to >= 0 && to < n && to != at) {
    keyBlip(key);
    focusCard(to);
  } else {
    focusCard(at);
  }
  return true;
}

bool Library::controlKey(WPARAM vk) {
  const HotId from = focus_;
  if (vk == VK_RETURN || vk == VK_SPACE) {
    // A tab is already picked; the rest act.
    if (from.kind != Hot::Tab) pressControl(from);
    dirty_ = true;
    return true;
  }
  if (vk == VK_ESCAPE) return false;
  if (!arrow(vk)) return false;
  const auto head = headerItems();
  if (std::find(head.begin(), head.end(), from) != head.end()) return headerKey(head, from, vk);
  const auto bar = barItems();
  if (std::find(bar.begin(), bar.end(), from) != bar.end()) return barKey(bar, from, vk);
  const auto above = aboveItems();
  if (std::find(above.begin(), above.end(), from) != above.end()) return aboveKey(above, from, vk);
  // Gone from the screen (an album deleted, the bar hidden): start over.
  focus_ = {};
  if (!toGrid()) barEntry();
  return true;
}

// Enter or Espacio on a control: it acts, and the keys stay on what is there afterwards.
void Library::pressControl(const HotId& from) {
  activate(from);
  menuFromKeys();
  // What it did may have taken it away ("Borrar historial" asks in its place).
  layout();
  if (from.kind == Hot::Clear && asking_) focus_ = {Hot::AskCancel};
  else if (rectOf(focus_).w <= 0 && focus_.kind != Hot::None) {
    if (from.kind == Hot::AskCancel || from.kind == Hot::AskClear) {
      focus_ = {Hot::Clear};
      if (rectOf(focus_).w <= 0 && !toGrid()) barEntry();
    } else if (from.kind == Hot::HideBar) {
      barEntry();
    } else {
      focus_ = {};
    }
  }
}

// The header: ← → go along it; ↓ from «» goes into the bar under it, else to the photos.
bool Library::headerKey(const std::vector<HotId>& head, const HotId& from, WPARAM vk) {
  const int i = int(std::find(head.begin(), head.end(), from) - head.begin());
  if (vk == VK_LEFT && i > 0) focusOn(head[i - 1]);
  else if (vk == VK_RIGHT && i + 1 < int(head.size())) focusOn(head[i + 1]);
  else if (vk == VK_DOWN) {
    if (from.kind == Hot::Toggle && !barHidden_) barEntry();
    else if (!toGrid()) {
      const auto above = aboveItems();
      if (!above.empty()) focusOn(above[0]);
      else barEntry();
    }
  }
  return true;
}

// The bar: ↑ ↓ in its order, ↑ from its top to «» (or the header's button closest across, where a
// narrow window has no «»), → back to the photos.
bool Library::barKey(const std::vector<HotId>& bar, const HotId& from, WPARAM vk) {
  const int i = int(std::find(bar.begin(), bar.end(), from) - bar.begin());
  if (vk == VK_UP) {
    if (i > 0) focusOn(bar[i - 1]);
    else {
      HotId up = overhead(rectOf(from));
      for (auto& h : headerItems())
        if (h.kind == Hot::Toggle) up = h;
      if (up.kind != Hot::None) focusOn(up);
    }
  } else if (vk == VK_DOWN && i + 1 < int(bar.size())) {
    focusOn(bar[i + 1]);
  } else if (vk == VK_RIGHT) {
    if (!toGrid()) {
      const auto above = aboveItems();
      if (!above.empty()) focusOn(above[0]);
    }
  }
  return true;
}

// What sits above the photos: beside each other, ↑ to the header, ↓ to the photos, ← to the bar.
bool Library::aboveKey(const std::vector<HotId>& above, const HotId& from, WPARAM vk) {
  const HotId next = beside(above, from, vk);
  if (next.kind != Hot::None) focusOn(next);
  else if (vk == VK_UP) {
    const HotId h = overhead(rectOf(from));
    if (h.kind != Hot::None) focusOn(h);
  } else if (vk == VK_DOWN) {
    toGrid();
  } else if (vk == VK_LEFT) {
    barEntry();
  }
  return true;
}

bool Library::dialogKey(WPARAM vk) {
  // Inside a dialog the keys stay among its controls; Escape closes it.
  if (vk == VK_ESCAPE) {
    const bool settings = dialog_.kind == DialogKind::Settings;
    closeDialog();
    if (settings) focusOn({Hot::Settings});  // back on its button
    return true;
  }
  if (dialog_.kind == DialogKind::Settings) return settingKey(vk);
  HotId& f = dialog_.focus;
  TextField* field = f.kind == Hot::DialogField ? activeField() : nullptr;
  if (dialog_.kind == DialogKind::Help || dialog_.kind == DialogKind::About) {
    // Atajos de teclado scrolls with the keys too, and "Acerca de Chrono" in a short window.
    const float step = vk == VK_UP ? -40.f : vk == VK_DOWN ? 40.f : vk == VK_PRIOR ? -300.f : vk == VK_NEXT ? 300.f
                     : vk == VK_HOME ? -1e6f : vk == VK_END ? 1e6f : 0.f;
    const bool about = dialog_.kind == DialogKind::About;
    if (step && about && aboutScroll(step)) return true;
    if (step && !about) {
      dialog_.scroll = std::max(0.f, std::min(dialog_.content, dialog_.scroll + step));
      dirty_ = true;
      return true;
    }
    if (!about) {
      if (vk == VK_RETURN || vk == VK_SPACE) closeDialog();
      return true;
    }
  }
  if (field) {
    if (vk == VK_RETURN) {
      // The name's form sends; the width's field (a number with no form) hands the keys down.
      if (dialog_.kind == DialogKind::Name) submitDialog();
      else {
        const HotId next = beside(dialogItems(), f, VK_DOWN);
        if (next.kind != Hot::None) f = next, dialog_.keys = true;
      }
      dirty_ = true;
      return true;
    }
    const bool number = dialog_.kind == DialogKind::Resize;
    if (number && (vk == VK_UP || vk == VK_DOWN)) {
      // A number field steps with ↑ ↓.
      const int w = _wtoi(field->text.c_str());
      const int next = std::max(1, std::min(int(dialog_.width), w + (vk == VK_UP ? 1 : -1)));
      field->text = std::to_wstring(next);
      field->all();
      field->typed = now();
      dirty_ = true;
      return true;
    }
    if (vk == VK_DOWN) {
      const HotId next = beside(dialogItems(), f, VK_DOWN);
      if (next.kind != Hot::None) f = next, dialog_.keys = true;
      dirty_ = true;
      return true;
    }
    if (fieldKey(*field, vk, hwnd_)) dialog_.problem.clear();
    dirty_ = true;
    return true;
  }
  if (vk == VK_RETURN || vk == VK_SPACE) {
    if (f.kind != Hot::None) activate(f);
    else submitDialog();
    dirty_ = true;
    return true;
  }
  if (arrow(vk)) {
    if (f.kind == Hot::None) {
      const auto items = dialogItems();
      if (!items.empty()) f = items[0];
    } else {
      const HotId next = beside(dialogItems(), f, vk);
      if (next.kind != Hot::None) f = next;
    }
    dialog_.keys = true;
    dirty_ = true;
  }
  return true;
}

void Library::pickFile() {
  // Ctrl+O: a photo or a video from anywhere, opened in the viewer.
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return;
  const std::wstring pattern = mediaPattern();
  const COMDLG_FILTERSPEC types[] = {{say::picturesAndVideos(), pattern.c_str()}};
  dialog->SetFileTypes(1, types);
  if (FAILED(dialog->Show(hwnd_))) return;
  ComPtr<IShellItem> item;
  PWSTR chosen = nullptr;
  if (SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) {
    Entry e;
    const bool ok = statFile(chosen, e);
    CoTaskMemFree(chosen);
    if (ok && onOpen) onOpen(e);
  }
}
