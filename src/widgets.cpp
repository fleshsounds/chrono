// The shared menu and text field (widgets.h).
#include "widgets.h"

#include <imm.h>

namespace {

D2D1::Matrix3x2F around(float cx, float cy, float scale) {
  return D2D1::Matrix3x2F::Scale(scale, scale, {cx, cy});
}

// Where Ctrl+← and Ctrl+→ stop: between a word and the spaces or signs around it.
bool wordBreak(wchar_t c) { return iswspace(c) || iswpunct(c); }

// .context-menu: at least 220 px wide, a 1 px border and 6 px of padding (`kMenuInset`) around
// 30 px rows; a divider adds 9 px over its row. A row is 10 px, the icon (15), 10 px, the label,
// its keys 16 px after it, a submenu's chevron (14) 10 px after, and 10 px.
constexpr float kMenuMinWidth = 220, kMenuInset = 7, kRowHeight = 30, kDividerGap = 9;
constexpr float kRowPad = 10, kIconSize = 15, kKeysGap = 16, kChevronSize = 14;
constexpr float kScrollLane = 8;    // added to a panel that scrolls, for its capsule
constexpr float kScreenMargin = 8;  // the least room between a menu and the window's edge
constexpr float kSubOverlap = 2;    // how far a submenu lies over its parent's edge
// How long the mouse rests on an item before its submenu opens, or another one closes (ms).
constexpr UINT kOpenSubWait = 120, kCloseSubWait = 220;
// The caret's blink: shown, then hidden, this long each (seconds).
constexpr double kCaretBlink = 0.53;

// A menu's label cut with "…" to be no wider than `room`.
std::wstring cutLabel(Gfx& gfx, const std::wstring& label, float room) {
  auto l = gfx.layout(label, 12, Weight::Regular);
  BOOL trailing = FALSE, inside = FALSE;
  DWRITE_HIT_TEST_METRICS m{};
  l->HitTestPoint(std::max(0.f, room - gfx.textWidth(L"…", 12, Weight::Regular)), 6, &trailing, &inside, &m);
  return label.substr(0, m.textPosition) + L"…";
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The menu

MenuPanel PopupMenu::make(Gfx& gfx, std::vector<MenuItem> items) const {
  MenuPanel p;
  p.items = std::move(items);
  float w = kMenuMinWidth, h = 2 * kMenuInset;
  for (auto& it : p.items) h += kRowHeight + (it.divider ? kDividerGap : 0);
  // A long one (the subtitles of a film) is as tall as the window lets it and scrolls.
  p.full = h;
  h = std::min(h, gfx.heightDip() - 2 * kScreenMargin);
  const float lane = h < p.full ? kScrollLane : 0;
  const float widest = gfx.widthDip() - 2 * kScreenMargin - lane;
  for (auto& it : p.items) {
    float rest = 2 * kMenuInset + kRowPad + kIconSize + kRowPad + kRowPad;
    if (!it.keys.empty()) rest += kKeysGap + gfx.textWidth(it.keys, 10, Weight::Regular);
    if (!it.items.empty()) rest += kRowPad + kChevronSize;
    // Nor is it wider than the window: a label too long for it is cut.
    if (std::ceil(rest + gfx.textWidth(it.label, 12, Weight::Regular)) > widest)
      it.label = cutLabel(gfx, it.label, widest - rest);
    w = std::max(w, std::ceil(rest + gfx.textWidth(it.label, 12, Weight::Regular)));
  }
  w = std::min(w, widest) + lane;
  p.r = {0, 0, w, h};
  p.hover.resize(p.items.size(), Tween{0});
  return p;
}

static void placeRows(MenuPanel& p) {
  p.rows.clear();
  float y = p.r.y + kMenuInset - p.scroll;
  const float w = p.r.w - 2 * kMenuInset - (p.full > p.r.h ? kScrollLane : 0);
  for (auto& it : p.items) {
    if (it.divider) y += kDividerGap;
    p.rows.push_back({p.r.x + kMenuInset, y, w, kRowHeight});
    y += kRowHeight;
  }
}

void PopupMenu::show(Gfx& gfx, std::vector<MenuItem> items, float x, float y, bool end, int owner) {
  close();
  owner_ = owner;
  MenuPanel p = make(gfx, std::move(items));
  const float W = gfx.widthDip(), H = gfx.heightDip(), w = p.r.w, h = p.r.h;
  // From the cursor toward the side with room, popping from that corner.
  p.left = end || x + w > W - kScreenMargin;
  p.up = y + h > H - kScreenMargin;
  p.r.x = p.left ? std::max(kScreenMargin, x - w) : x;
  p.r.y = p.up ? std::max(kScreenMargin, y - h) : y;
  placeRows(p);
  p.in.play(0, 1, 0.3, kSpring);
  panels_.push_back(std::move(p));
}

void PopupMenu::scrollTo(int panel, float to) {
  MenuPanel& p = panels_[panel];
  to = std::min(p.full - p.r.h, std::max(0.f, to));
  if (to == p.scroll) return;
  p.scroll = to;
  placeRows(p);
  // Its submenu stood beside a row that moved.
  p.open = -1;
  panels_.resize(panel + 1);
}

bool PopupMenu::wheel(float x, float y, float delta) {
  for (int m = int(panels_.size()) - 1; m >= 0; m--) {
    if (!panels_[m].r.contains(x, y)) continue;
    if (panels_[m].full <= panels_[m].r.h) return false;
    scrollTo(m, panels_[m].scroll + delta);
    return true;
  }
  return false;
}

void PopupMenu::close() {
  panels_.clear();
  pendingPanel_ = pendingItem_ = -1;
  focusPanel_ = focusItem_ = -1;
}

void PopupMenu::openSub(Gfx& gfx, int index, int item, bool keyboard) {
  if (index < 0 || index >= int(panels_.size())) return;
  panels_.resize(index + 1);
  MenuPanel& parent = panels_[index];
  if (item < 0 || item >= int(parent.items.size()) || parent.items[item].items.empty()) return;
  parent.open = item;
  MenuPanel sub = make(gfx, parent.items[item].items);
  // Beside its parent, or on its left when there is no room; its first row level with the item.
  const float W = gfx.widthDip(), H = gfx.heightDip();
  const RectF row = parent.rows[item];
  sub.left = parent.r.right() - kSubOverlap + sub.r.w > W - kScreenMargin;
  sub.r.x = sub.left ? std::max(kScreenMargin, parent.r.x - sub.r.w + kSubOverlap) : parent.r.right() - kSubOverlap;
  sub.r.y = std::max(kScreenMargin, std::min(row.y - kMenuInset, H - kScreenMargin - sub.r.h));
  placeRows(sub);
  sub.in.play(0, 1, 0.3, kSpring);
  panels_.push_back(std::move(sub));
  if (keyboard) {
    focusPanel_ = index + 1;
    focusItem_ = 0;
  }
}

bool PopupMenu::contains(float x, float y) const {
  for (auto& p : panels_)
    if (p.r.contains(x, y)) return true;
  return false;
}

bool PopupMenu::hit(float x, float y, int& panel, int& item) const {
  for (int m = int(panels_.size()) - 1; m >= 0; m--) {
    if (!panels_[m].r.contains(x, y)) continue;
    for (size_t i = 0; i < panels_[m].rows.size(); i++)
      if (panels_[m].rows[i].contains(x, y)) {
        panel = m;
        item = int(i);
        return true;
      }
    panel = m;
    item = -1;
    return true;
  }
  return false;
}

UINT PopupMenu::rest(int panel, int item) {
  if (panel < 0 || panel >= int(panels_.size())) return 0;
  // The mouse takes over from the keys.
  focusPanel_ = focusItem_ = -1;
  pendingPanel_ = panel;
  pendingItem_ = item;
  const bool sub = item >= 0 && !panels_[panel].items[item].items.empty();
  if (sub && panels_[panel].open == item) return 0;
  if (!sub && panels_[panel].open < 0) return 0;
  if (item < 0) return 0;
  // A short wait, so crossing a menu toward its submenu does not swap it on the way.
  return sub ? kOpenSubWait : kCloseSubWait;
}

void PopupMenu::settle(Gfx& gfx) {
  const int panel = pendingPanel_, item = pendingItem_;
  if (panel < 0 || panel >= int(panels_.size())) return;
  if (item >= 0 && item < int(panels_[panel].items.size()) && !panels_[panel].items[item].items.empty()) {
    if (panels_[panel].open != item) openSub(gfx, panel, item, false);
  } else if (panels_[panel].open >= 0) {
    panels_[panel].open = -1;
    panels_.resize(panel + 1);
  }
}

std::function<void()> PopupMenu::click(Gfx& gfx, int panel, int item) {
  if (panel < 0 || panel >= int(panels_.size()) || item < 0 || item >= int(panels_[panel].items.size())) return {};
  const MenuItem& it = panels_[panel].items[item];
  if (it.disabled) return {};
  if (!it.items.empty()) {
    if (panels_[panel].open == item) {
      panels_[panel].open = -1;
      panels_.resize(panel + 1);
    } else {
      openSub(gfx, panel, item, false);
    }
    return {};
  }
  std::function<void()> action = it.action;
  close();
  return action ? action : [] {};
}

bool PopupMenu::key(Gfx& gfx, WPARAM vk, std::function<void()>& action) {
  const bool took = press(gfx, vk, action);
  // The item the keys are on is in view.
  if (focusPanel_ >= 0 && focusPanel_ < int(panels_.size()) && focusItem_ >= 0) {
    const MenuPanel& p = panels_[focusPanel_];
    if (focusItem_ < int(p.rows.size()) && p.full > p.r.h) {
      const RectF row = p.rows[focusItem_];
      if (row.y < p.r.y + kMenuInset) scrollTo(focusPanel_, p.scroll - (p.r.y + kMenuInset - row.y));
      else if (row.bottom() > p.r.bottom() - kMenuInset)
        scrollTo(focusPanel_, p.scroll + row.bottom() - (p.r.bottom() - kMenuInset));
    }
  }
  return took;
}

bool PopupMenu::press(Gfx& gfx, WPARAM vk, std::function<void()>& action) {
  if (panels_.empty()) return false;
  if (focusPanel_ < 0 || focusPanel_ >= int(panels_.size())) {
    focusPanel_ = int(panels_.size()) - 1;
    focusItem_ = -1;
  }
  MenuPanel& p = panels_[focusPanel_];
  const int n = int(p.items.size());
  auto step = [&](int from, int dir) {
    for (int k = 0, i = from; k < n; k++) {
      i = (i + dir + n) % n;
      if (!p.items[i].disabled) return i;
    }
    return from;
  };
  switch (vk) {
    case VK_DOWN: focusItem_ = step(focusItem_ < 0 ? -1 : focusItem_, 1); return true;
    case VK_UP: focusItem_ = step(focusItem_ < 0 ? 0 : focusItem_, -1); return true;
    case VK_HOME: focusItem_ = step(-1, 1); return true;
    case VK_END: focusItem_ = step(0, -1); return true;
    case VK_RIGHT:
      if (focusItem_ >= 0 && !p.items[focusItem_].items.empty()) openSub(gfx, focusPanel_, focusItem_, true);
      return true;
    case VK_LEFT:
    case VK_ESCAPE:
      // A submenu goes back to its parent; the menu itself closes on Escape.
      if (focusPanel_ > 0) {
        const int parent = focusPanel_ - 1;
        focusItem_ = panels_[parent].open;
        panels_[parent].open = -1;
        panels_.resize(parent + 1);
        focusPanel_ = parent;
        return true;
      }
      if (vk == VK_ESCAPE) {
        close();
        return true;
      }
      return true;
    case VK_RETURN:
    case VK_SPACE:
      if (focusItem_ < 0) return true;
      if (!p.items[focusItem_].items.empty()) {
        openSub(gfx, focusPanel_, focusItem_, true);
        return true;
      }
      action = click(gfx, focusPanel_, focusItem_);
      return true;
  }
  return false;
}

bool PopupMenu::animating(double t) const {
  for (auto& p : panels_) {
    if (p.in.active(t)) return true;
    for (auto& h : p.hover)
      if (h.active(t)) return true;
  }
  return false;
}

void PopupMenu::draw(Gfx& gfx, const MenuLook& look, double t, int hotPanel, int hotItem, int pressedPanel,
                     int pressedItem) {
  auto* dc = gfx.dc();
  for (size_t m = 0; m < panels_.size(); m++) {
    MenuPanel& panel = panels_[m];
    const RectF& r = panel.r;
    // menu-pop: from 86 %, fading in, on the spring, out of the corner it opens from.
    const float q = float(panel.in.value(t));
    const float k = 0.86f + 0.14f * q;
    const float o = std::min(1.f, std::max(0.f, float(panel.in.progress(t)) * 2));
    const auto world = around(panel.left ? r.right() : r.x, panel.up ? r.bottom() : r.y, k);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
    if (look.background) look.background({0, 0, r.w, r.h}, o);
    dc->SetTransform(world);
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), o),
                  nullptr);
    const bool scrolls = panel.full > r.h;
    if (scrolls) dc->PushAxisAlignedClip(D2D1::RectF(r.x + 1, r.y + 1, r.right() - 1, r.bottom() - 1), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (size_t i = 0; i < panel.items.size() && i < panel.rows.size(); i++) {
      const MenuItem& it = panel.items[i];
      const RectF row = panel.rows[i];
      if (row.bottom() < r.y || row.y > r.bottom()) continue;
      if (it.divider)
        dc->FillRectangle(D2D1::RectF(row.x + 10, row.y - 5, row.right() - 10, row.y - 4), gfx.solid(look.line));
      const bool hot = !it.disabled && int(m) == hotPanel && int(i) == hotItem;
      panel.hover[i].go(hot || panel.open == int(i) ? 1 : 0, 0.16, kLinear);
      const float h = it.disabled ? 0 : float(panel.hover[i].value(t));
      const bool keyed = int(m) == focusPanel_ && int(i) == focusItem_;
      const float alpha = it.disabled ? .45f : 1;
      // Pressed, it squishes to 96 %; reached by the keys, it grows to 103 %.
      const bool down = !it.disabled && int(m) == pressedPanel && int(i) == pressedItem && hot;
      const float scale = down ? .96f : keyed ? 1.03f : 1;
      if (scale != 1) dc->SetTransform(around(row.cx(), row.cy(), scale) * world);
      const auto rr = D2D1::RoundedRect(row.d2d(), 8, 8);
      if (keyed) dc->FillRoundedRectangle(rr, gfx.solid(look.keyFill));
      else if (h > 0) dc->FillRoundedRectangle(rr, gfx.solid(withAlpha(look.hover, h)));
      const D2D1_COLOR_F ink = keyed ? look.keyText : look.text;
      const D2D1_COLOR_F iconInk = keyed ? look.keyText : withAlpha(look.icon, look.iconAlpha);
      const char* icon = it.checked == 1 ? "check" : it.icon;
      if (icon) {
        const Baked b = gfx.icon(icon, kIconSize, it.checked == 1 ? ink : iconInk, false, look.inkShadow);
        gfx.draw(b, gfx.onPixel(b, row.x + kRowPad), gfx.onPixel(b, row.cy() - kIconSize / 2), alpha);
      }
      float right = row.right() - kRowPad;
      if (!it.items.empty()) {
        const Baked b = gfx.icon("chevron_right", kChevronSize, iconInk, false, look.inkShadow);
        gfx.draw(b, gfx.onPixel(b, right - kChevronSize), gfx.onPixel(b, row.cy() - kChevronSize / 2), alpha);
        right -= kChevronSize + kRowPad;
      }
      if (!it.keys.empty()) {
        Baked keys = gfx.text(it.keys, 10, Weight::Regular, iconInk, look.inkShadow);
        gfx.draw(keys, right - keys.w, std::round(row.cy() - keys.h / 2), alpha);
      }
      Baked label = gfx.text(it.label, 12, Weight::Regular, ink, look.inkShadow);
      gfx.draw(label, row.x + kRowPad + kIconSize + kRowPad, std::round(row.cy() - label.h / 2), alpha);
      if (scale != 1) dc->SetTransform(world);
    }
    if (scrolls) {
      dc->PopAxisAlignedClip();
      const float lane = r.h - 12, bar = std::max(30.f, lane * r.h / panel.full);
      if (look.capsule) look.capsule({r.right() - 15, r.y + 6 + (lane - bar) * panel.scroll / (panel.full - r.h), 14, bar});
    }
    dc->PopLayer();
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

// ---------------------------------------------------------------------------------------------
// The text field

namespace {

// Whether the units at `i` and after it are the two halves of one character (an emoji), which the
// caret never parts.
bool pairAt(const std::wstring& s, int i) {
  return i >= 0 && i + 1 < int(s.size()) && IS_SURROGATE_PAIR(s[i], s[i + 1]);
}
int before(const std::wstring& s, int i) { return i - (pairAt(s, i - 2) ? 2 : 1); }
int after(const std::wstring& s, int i) { return i + (pairAt(s, i) ? 2 : 1); }

}  // namespace

void dropTyped(HWND hwnd) {
  MSG typed;
  PeekMessageW(&typed, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);
}

int fieldHit(Gfx& gfx, TextField& f, float x) {
  auto l = gfx.layout(f.text, 12, Weight::Semibold);
  BOOL trailing = FALSE, inside = FALSE;
  DWRITE_HIT_TEST_METRICS m{};
  l->HitTestPoint(x - (f.box.x + 1 + f.pad) + f.scroll, 6, &trailing, &inside, &m);
  return std::min(int(f.text.size()), int(m.textPosition + (trailing ? m.length : 0)));
}

void fieldWord(TextField& f, int at) {
  int a = at, b = at;
  while (a > 0 && !iswspace(f.text[a - 1])) a--;
  while (b < int(f.text.size()) && !iswspace(f.text[b])) b++;
  f.anchor = a;
  f.caret = b;
  f.typed = now();
}

bool fieldChar(TextField& f, wchar_t c) {
  if (c < 32 || c == 127) return false;
  if (f.digits && (c < L'0' || c > L'9')) return false;
  const int lo = std::min(f.caret, f.anchor), hi = std::max(f.caret, f.anchor);
  f.text.erase(lo, hi - lo);
  f.caret = f.anchor = lo;
  f.typed = now();
  // (One in two halves goes in whole or not at all.)
  if (f.text.size() + (IS_HIGH_SURROGATE(c) ? 2 : 1) > f.limit) return true;
  if (IS_LOW_SURROGATE(c) && (lo == 0 || !IS_HIGH_SURROGATE(f.text[lo - 1]))) return true;
  f.text.insert(f.text.begin() + f.caret, c);
  f.caret = f.anchor = f.caret + 1;
  return true;
}

namespace {

void copySelection(const TextField& f, HWND owner) {
  const int lo = std::min(f.caret, f.anchor), hi = std::max(f.caret, f.anchor);
  if (lo == hi || !OpenClipboard(owner)) return;
  EmptyClipboard();
  const std::wstring part = f.text.substr(lo, hi - lo);
  if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (part.size() + 1) * sizeof(wchar_t))) {
    memcpy(GlobalLock(mem), part.c_str(), (part.size() + 1) * sizeof(wchar_t));
    GlobalUnlock(mem);
    if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
  }
  CloseClipboard();
}

// The clipboard's text typed in, on one line. False when the clipboard could not be opened.
bool paste(TextField& f, HWND owner) {
  if (!OpenClipboard(owner)) return false;
  std::wstring pasted;
  if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
    if (auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
      pasted = text;
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  for (wchar_t c : pasted) fieldChar(f, c == L'\n' || c == L'\r' || c == L'\t' ? L' ' : c);
  return true;
}

}  // namespace

bool fieldKey(TextField& f, WPARAM vk, HWND owner) {
  // (AltGr, which writes a letter with A or C on some keyboards, is Ctrl and Alt together.)
  const bool shift = GetKeyState(VK_SHIFT) < 0, ctrl = ctrlDown();
  const int size = int(f.text.size());
  const int lo = std::min(f.caret, f.anchor), hi = std::max(f.caret, f.anchor);
  auto wordLeft = [&](int i) {
    while (i > 0 && wordBreak(f.text[i - 1])) i--;
    while (i > 0 && !wordBreak(f.text[i - 1])) i--;
    return i;
  };
  auto wordRight = [&](int i) {
    while (i < size && !wordBreak(f.text[i])) i++;
    while (i < size && wordBreak(f.text[i])) i++;
    return i;
  };
  auto move = [&](int to) {
    f.caret = std::min(std::max(0, to), size);
    if (!shift) f.anchor = f.caret;
  };
  auto cut = [&](int from, int to) {
    f.text.erase(from, to - from);
    f.caret = f.anchor = from;
  };
  switch (vk) {
    case VK_LEFT:
      if (!shift && lo != hi) f.caret = f.anchor = lo;
      else move(ctrl ? wordLeft(f.caret) : before(f.text, f.caret));
      break;
    case VK_RIGHT:
      if (!shift && lo != hi) f.caret = f.anchor = hi;
      else move(ctrl ? wordRight(f.caret) : after(f.text, f.caret));
      break;
    case VK_HOME: move(0); break;
    case VK_END: move(size); break;
    case VK_BACK:
      if (lo != hi) cut(lo, hi);
      else if (f.caret > 0) cut(ctrl ? wordLeft(f.caret) : before(f.text, f.caret), f.caret);
      break;
    case VK_DELETE:
      if (lo != hi) cut(lo, hi);
      else if (f.caret < size) cut(f.caret, ctrl ? wordRight(f.caret) : after(f.text, f.caret));
      break;
    case 'A':
      if (!ctrl) return false;
      f.all();
      break;
    case 'C':
      if (!ctrl) return false;
      copySelection(f, owner);
      break;
    case 'X':
      if (!ctrl) return false;
      copySelection(f, owner);
      if (lo != hi) cut(lo, hi);
      break;
    case 'V':
      if (!ctrl || !paste(f, owner)) return false;
      break;
    default:
      return false;
  }
  f.typed = now();
  return true;
}

void placeComposition(Gfx& gfx, const TextField& f, HWND hwnd) {
  HIMC context = ImmGetContext(hwnd);
  if (!context) return;
  auto l = gfx.layout(f.text, 12, Weight::Semibold);
  DWRITE_HIT_TEST_METRICS m{};
  float cx = 0, cy = 0;
  l->HitTestTextPosition(UINT32(f.caret), FALSE, &cx, &cy, &m);
  const float s = gfx.scale(), top = f.box.cy() - m.height / 2;
  const LONG x = std::lround((f.box.x + 1 + f.pad - f.scroll + cx) * s), y = std::lround(top * s);
  COMPOSITIONFORM text{CFS_POINT, {x, y}, {}};
  ImmSetCompositionWindow(context, &text);
  // Its list of candidates keeps clear of the field.
  CANDIDATEFORM list{0, CFS_EXCLUDE, {x, y}, {x, std::lround(f.box.y * s), x + 1, std::lround(f.box.bottom() * s)}};
  ImmSetCandidateWindow(context, &list);
  ImmReleaseContext(hwnd, context);
}

// `.nav-edit input`, `.album-name input`: glass with an inset shade, the accent's border and a
// soft glow while it has the keys, the selection in the accent's tint.
void drawField(Gfx& gfx, TextField& f, const FieldLook& look, bool focused, double t, bool invalid, bool calm) {
  auto* dc = gfx.dc();
  const RectF& b = f.box;
  const auto rr = D2D1::RoundedRect(b.d2d(), 6, 6);
  if (focused) gfx.draw(gfx.shadows({b.w, b.h, 6}, {{0, 0, 12, 0, look.glow}}), b.x, b.y);
  dc->FillRoundedRectangle(rr, gfx.solid(look.fill));
  {  // inset 0 1px 2px var(--edge)
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    gfx.factory()->CreateRoundedRectangleGeometry(rr, &clip);
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
    dc->FillRectangle(D2D1::RectF(b.x, b.y, b.right(), b.y + 1), gfx.solid(look.edge));
    dc->FillRectangle(D2D1::RectF(b.x, b.y + 1, b.right(), b.y + 2), gfx.solid(withAlpha(look.edge, .5f)));
    dc->PopLayer();
  }
  const D2D1_COLOR_F border = focused ? look.focus : invalid ? look.danger : look.edge;
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x + .5f, b.y + .5f, b.right() - .5f, b.bottom() - .5f), 5.5f, 5.5f),
                           gfx.solid(border), 1);
  // The text, slid left when it is longer than the box so the caret stays in view.
  auto l = gfx.layout(f.text, 12, Weight::Semibold);
  DWRITE_HIT_TEST_METRICS m{};
  float cx = 0, cy = 0;
  l->HitTestTextPosition(UINT32(f.caret), FALSE, &cx, &cy, &m);
  const float inner = b.w - 2 - 2 * f.pad;
  if (cx - f.scroll > inner) f.scroll = cx - inner;
  if (cx - f.scroll < 0) f.scroll = cx;
  DWRITE_TEXT_METRICS tm{};
  l->GetMetrics(&tm);
  f.scroll = std::max(0.f, std::min(f.scroll, std::max(0.f, tm.widthIncludingTrailingWhitespace + 1 - inner)));
  const float tx = b.x + 1 + f.pad - f.scroll, ty = std::round(b.cy() - tm.height / 2);
  dc->PushAxisAlignedClip(D2D1::RectF(b.x + 1, b.y + 1, b.right() - 1, b.bottom() - 1), D2D1_ANTIALIAS_MODE_ALIASED);
  const int lo = std::min(f.caret, f.anchor), hi = std::max(f.caret, f.anchor);
  if (focused && lo != hi) {
    UINT32 count = 0;
    l->HitTestTextRange(UINT32(lo), UINT32(hi - lo), 0, 0, nullptr, 0, &count);
    std::vector<DWRITE_HIT_TEST_METRICS> runs(count);
    l->HitTestTextRange(UINT32(lo), UINT32(hi - lo), 0, 0, runs.data(), count, &count);
    for (auto& run : runs)
      dc->FillRectangle(D2D1::RectF(tx + run.left, ty + run.top, tx + run.left + run.width, ty + run.top + run.height),
                        gfx.solid(look.selection));
  }
  dc->DrawTextLayout({tx, ty}, l.Get(), gfx.solid(look.text), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
  // The caret (none over a selection): steady for a moment after each change, then blinking.
  if (focused && lo == hi && (calm || int((t - f.typed) / kCaretBlink) % 2 == 0)) {
    const float x = std::round(tx + cx);
    dc->FillRectangle(D2D1::RectF(x, ty + m.top, x + 1, ty + m.top + m.height), gfx.solid(look.text));
  }
  dc->PopAxisAlignedClip();
}
