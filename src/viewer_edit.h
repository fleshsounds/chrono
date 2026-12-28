// The editor in the viewer (Chrono 1's components/Editor.svelte): what it holds while a photo is
// edited. The viewer drives it in viewer_edit.cpp; edit.h has the arithmetic, edit_render.h draws
// the photo and edit_files.h writes it.
#pragma once

#include "anim.h"
#include "edit.h"
#include "edit_render.h"
#include "image.h"
#include "viewer.h"

constexpr UINT WM_APP_EDIT = WM_APP + 40;  // lParam: EditNews* (the viewer takes ownership)

// The photo in the editor, read once on a worker: whole, for saving; smaller when the graphics card
// cannot take it whole; a small copy for the effects' bubbles; and what Automático picks for it.
struct EditPhoto {
  Upright full, shown, thumb;
  edit::Lights lights{};
};

// What a worker of the editor has to say.
struct EditNews {
  enum Kind {
    About,     // whether the photo on show has an original kept, moves, or has more pages
    Opened,    // the photo is ready to edit
    Saved,     // written, over the photo or as a copy
    Restored,  // the original is back in its place
  } kind;
  uint64_t ticket = 0;
  std::wstring path, error;
  bool original = false, animated = false, severalPages = false;
  std::shared_ptr<EditPhoto> photo;
};

enum class EditTab { Crop, Light, Effects };

// A slider's pill. `what`: one of Luz y color, or the two below.
struct EditSlide {
  static constexpr int kStraighten = 100, kIntensity = 101;
  int what = 0;
  RectF r, rail;
  Tween in{1}, knob{1}, focus{0};
};

// An effect's bubble, with the photo inside.
struct EditBall {
  RectF r, ball;
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID2D1Bitmap1> bitmap;
  Tween in{1}, size{1}, on{0}, glow{0};
};

struct Editor {
  Entry file;
  bool replaceable = true;  // an AVIF, or a TIFF of several pages, is only saved as a copy
  uint64_t ticket = 0;
  std::shared_ptr<EditPhoto> photo;  // once read
  bool ready = false;                // the edit took the photo's place
  // The quarter turns it started with, which Reiniciar goes back to, and how the viewer had the
  // photo turned.
  int startTurn = 0, turnedBefore = 0;

  edit::Edit edit;
  edit::History history;
  EditTab tab = EditTab::Light;
  int chosen = -1;  // the effect the intensity's slider moves: the last one turned on or picked
  bool comparing = false, saving = false;
  bool rewritten = false;       // Guardar wrote over the photo: it is read again as the editor goes
  bool leaving = false;         // the viewer is closing, and the edit goes with it
  std::function<void()> then;   // what to do once saved

  // The edit on the graphics card, and what it was drawn from.
  edit::Renderer renderer, thumbs;
  ComPtr<ID3D11Texture2D> picture;
  ComPtr<ID2D1Bitmap1> bitmap;
  edit::Edit drawn;
  double drawnScale = 0;
  edit::Size fitted;        // the size the photo on screen was fitted at
  bool thumbsDue = false;

  // The controls: the column, and the tool's own.
  std::vector<Bubble> tools, pills;
  std::vector<EditSlide> slides;
  std::vector<EditBall> balls;
  RectF controls;             // around the tool's own
  int hotBall = -1, downBall = -1, downSlide = -1;
  int keptSlide = -1;         // the last one the mouse moved: it keeps the arrows

  // The crop frame.
  RectF frame;  // on screen, with the photo it lies on in `stage`
  RectF stage;
  Tween cropIn{1};
  struct Grab {
    int handle;  // edit::Handle
    float x, y;
    edit::Crop start;
  };
  std::optional<Grab> grab;
};
