// Pieces the library and the viewer share: the right-click menu (Chrono 1's ContextMenu) and a
// one-line text field. Each window draws them in its own look (`MenuLook`, `FieldLook`).
#pragma once

#include "anim.h"
#include "gfx.h"

// A choice in a menu: an action, a check that shows while it is on, or a submenu beside it.
struct MenuItem {
  std::wstring label;
  const char* icon = nullptr;
  bool divider = false;  // starts a new group, under a thin line
  bool disabled = false;
  int checked = -1;  // -1: not a choice; 0 or 1
  std::vector<MenuItem> items;
  std::function<void()> action;
  std::wstring keys;  // its shortcut, shown at the right ("Ctrl+C")
};

struct MenuPanel {
  std::vector<MenuItem> items;
  RectF r;
  std::vector<RectF> rows;
  std::vector<Tween> hover;
  bool left = false, up = false;  // the corner it pops from
  int open = -1;                  // the item whose submenu is open
  float full = 0, scroll = 0;     // taller than the window, its rows scroll
  Tween in{0};
};

// How a window draws its menus.
struct MenuLook {
  D2D1_COLOR_F text, icon, hover, line, keyFill, keyText;
  bool inkShadow = false;  // the viewer's white ink keeps a soft shadow over any picture
  float iconAlpha = 1;
  // The panel's glass, in the panel's own coordinates (0, 0 at its top left).
  std::function<void(const RectF& box, float opacity)> background;
  // The scroll bar's capsule, in a 14 px lane.
  std::function<void(const RectF& lane)> capsule;
};

class PopupMenu {
 public:
  bool isOpen() const { return !panels_.empty(); }
  int owner() const { return owner_; }
  // Opens at (x, y) toward the side with room (`end`: toward the left of x).
  void show(Gfx& gfx, std::vector<MenuItem> items, float x, float y, bool end, int owner = 0);
  void close();
  bool contains(float x, float y) const;
  bool hit(float x, float y, int& panel, int& item) const;
  // The mouse on an item: returns how long to wait before its submenu opens (or another one
  // closes), 0 when nothing should change. `settle` then does it.
  UINT rest(int panel, int item);
  void settle(Gfx& gfx);
  // A click on an item: opens or closes its submenu, or gives back its action (the menu closed).
  std::function<void()> click(Gfx& gfx, int panel, int item);
  // The wheel over a panel that scrolls; false anywhere else (the wheel then closes the menu).
  bool wheel(float x, float y, float delta);
  // The keys (Chrono 1's ContextMenu): ↑ ↓ Inicio Fin move, → opens a submenu, ← and Escape go
  // back, Enter and Espacio act. Returns true when it took the key; `action` gets what to run.
  bool key(Gfx& gfx, WPARAM vk, std::function<void()>& action);
  bool animating(double t) const;
  void draw(Gfx& gfx, const MenuLook& look, double t, int hotPanel, int hotItem, int pressedPanel,
            int pressedItem);

 private:
  void openSub(Gfx& gfx, int panel, int item, bool keyboard);
  void scrollTo(int panel, float to);
  bool press(Gfx& gfx, WPARAM vk, std::function<void()>& action);
  MenuPanel make(Gfx& gfx, std::vector<MenuItem> items) const;
  std::vector<MenuPanel> panels_;
  int owner_ = 0;
  int pendingPanel_ = -1, pendingItem_ = -1;
  int focusPanel_ = -1, focusItem_ = -1;  // the item the keys are on
};

// A one-line text field.
struct TextField {
  std::wstring text;
  int caret = 0, anchor = 0;  // the selection runs between them
  float scroll = 0;           // how far the text slid left to show the caret
  float pad = 8;              // the space inside its border, left and right
  double typed = 0;           // the caret shows steadily for a moment after each change
  RectF box;
  bool selecting = false;
  size_t limit = 60;     // maxlength
  bool digits = false;   // a number field: only digits
  void all() {
    anchor = 0;
    caret = int(text.size());
  }
};
struct FieldLook {
  D2D1_COLOR_F fill, edge, focus, glow, text, selection, danger;
};
// Each returns true when the field changed or took the key.
bool fieldKey(TextField& f, WPARAM vk, HWND owner);
bool fieldChar(TextField& f, wchar_t c);
// The character of the key press that has just opened a field is not typed in it.
void dropTyped(HWND hwnd);
int fieldHit(Gfx& gfx, TextField& f, float x);
void fieldWord(TextField& f, int at);  // a double click selects the word there
// Windows composes text (Japanese, Chinese, Korean) in a window of its own: at the field's caret.
void placeComposition(Gfx& gfx, const TextField& f, HWND hwnd);
void drawField(Gfx& gfx, TextField& f, const FieldLook& look, bool focused, double t, bool invalid, bool calm);
