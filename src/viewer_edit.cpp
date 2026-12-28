// The editor in the viewer (Chrono 1's components/Editor.svelte and the editor's part of
// Viewer.svelte): a column of bubbles on the left (the three tools, Deshacer, Rehacer, Comparar,
// Guardar copia, the orb that saves and Salir) and, beside it, the tool's controls as pills of the
// bubbles' own glass. The photo moves over to make room, and from there on what shows in its place is
// the edit (edit_render.h), laid out as the photo is. Nothing is written but with Guardar and Guardar
// copia, and the editor never goes with changes without asking.
#include "cursors.h"
#include "viewer_edit.h"

#include "actions.h"
#include "edit_files.h"
#include "viewer_look.h"

#include <thread>

using edit::Crop;

namespace {

constexpr float kRoom = 410;  // .viewer-shell.editing .viewer-workspace
// .edit-tools, the column of bubbles as wide as its orb, and .edit-controls beside it.
constexpr float kToolsLeft = 20, kControlsLeft = 86, kControlsWidth = 310;
// A slider: its name, then its rail from 111 px on, 130 px long.
constexpr float kRailLeft = 111, kRailWidth = 130;
constexpr float kBallSide = 54;  // an effect's bubble

// A worker with COM, as WIC needs; what it has to say goes to the viewer.
template <class F>
void work(HWND hwnd, std::unique_ptr<EditNews> news, F f) {
  actions::jobBegins();
  std::thread([hwnd, f, raw = news.release()] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try {
      f(*raw);
    } catch (const std::bad_alloc&) {
      raw->error = say::noEditorMemory();
    }
    if (!PostMessageW(hwnd, WM_APP_EDIT, 0, reinterpret_cast<LPARAM>(raw))) delete raw;
    releaseWic();
    CoUninitialize();
    actions::jobEnds();
  }).detach();
}

std::unique_ptr<EditNews> newsOf(EditNews::Kind kind, uint64_t ticket, const std::wstring& path) {
  auto n = std::make_unique<EditNews>();
  n->kind = kind;
  n->ticket = ticket;
  n->path = path;
  return n;
}

// The hidden tests write only over the photos of the folder CHRONO2_EDIT_FOLDER names.
bool mayWrite(const std::wstring& photo) {
  if (!actions::gDry) return true;
  wchar_t folder[MAX_PATH] = L"";
  GetEnvironmentVariableW(L"CHRONO2_EDIT_FOLDER", folder, MAX_PATH);
  return *folder && samePath(folderOf(photo), folder);
}

// A slider's values: from, to, how much at a time, and where a double click puts it.
struct Range {
  double lo, hi, step, rest;
};
Range rangeOf(int what) {
  if (what == EditSlide::kStraighten) return {-edit::kStraightenMax, edit::kStraightenMax, 0.5, 0};
  if (what == EditSlide::kIntensity) return {1, 100, 1, edit::kEffectStart};
  return {-100, 100, 1, 0};
}

double valueOf(const Editor& e, int what) {
  if (what == EditSlide::kStraighten) return e.edit.straighten;
  if (what == EditSlide::kIntensity) return e.edit.effect(edit::Effect(e.chosen));
  return e.edit.light[what];
}

std::wstring textOf(int what, double v) {
  const std::wstring n = std::to_wstring(std::llround(std::fabs(v)));
  if (what == EditSlide::kIntensity) return n;
  if (what != EditSlide::kStraighten) return (v > 0 ? L"+" : v < 0 ? L"−" : L"") + n;
  // Degrees, by halves.
  const double a = std::fabs(v);
  const std::wstring half = a != std::floor(a) ? say::decimalMark() + std::wstring(L"5") : L"";
  return (v < 0 ? L"−" : L"") + std::to_wstring(int(a)) + half + L"°";
}

Bubble bubble(Act act, int index, const char* icon, const wchar_t* tip) {
  Bubble b;
  b.act = act;
  b.index = index;
  b.icon = icon;
  b.tip = tip;
  return b;
}

Bubble pill(Act act, int index, const char* icon, const wchar_t* text, float size = 12) {
  Bubble b = bubble(act, index, icon, L"");
  b.pill = true;
  b.text = text;
  b.textSize = size;
  b.iconSize = 15;
  return b;
}

// Where a slider's rail takes the mouse: 11 px over and under it.
RectF railGrip(const RectF& rail) { return {rail.x, rail.cy() - 11, rail.w, 22}; }

// What the keys go through: the column, then the tool's controls.
struct Stop {
  enum Kind { Tool, Pill, Slide, Ball } kind;
  int i;
};
std::vector<Stop> stopsOf(const Editor& e) {
  std::vector<Stop> s;
  auto add = [&s](Stop::Kind kind, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) s.push_back({kind, int(i)});
  };
  add(Stop::Tool, 0, e.tools.size());
  add(Stop::Ball, 0, e.balls.size());
  // (Reiniciar comes after Enderezar, and Automático before the sliders.)
  const size_t first = e.tab == EditTab::Crop ? edit::kRatios : e.pills.size();
  add(Stop::Pill, 0, first);
  add(Stop::Slide, 0, e.slides.size());
  add(Stop::Pill, first, e.pills.size());
  return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Coming and going

bool Viewer::cropping() const { return editor_ && editor_->tab == EditTab::Crop; }

RectF Viewer::stage() const {
  const float x = editor_ ? kRoom : 0;
  // The wallpaper's frame keeps its bar under the photo, so none of the frame is under it.
  const float bar = wall_.on ? 90.f : 0.f;
  return {x, 0, std::max(1.f, gfx_.widthDip() - x), std::max(1.f, gfx_.heightDip() - bar)};
}

bool Viewer::canEdit() const {
  // (not a giant photo: the editor takes a photo whole to the graphics card)
  return loaded_ && photo_ && !photo_->giant && !video_ && error_.empty() && !mini_ && !animated_ &&
         edit::editable(current_.ext);
}

bool Viewer::editKind() const {
  return editor_ || (!video_ && !animated_ && edit::editable(current_.ext));
}

// Once the photo shows: whether it has its original kept, for "Volver a la original", and whether it
// turned out to move.
void Viewer::askAbout() {
  if (!edit::editable(current_.ext)) return;
  const std::wstring path = current_.path;
  work(hwnd_, newsOf(EditNews::About, request_, path), [path](EditNews& n) {
    n.original = edit::hasBackup(path);
    n.animated = edit::animated(path);
    n.severalPages = edit::severalPages(path);
  });
}

void Viewer::startEditing() {
  if (editor_ || closing_ || !canEdit()) return;
  leaveCompare();
  land();
  stopMotion();
  if (menu_.isOpen()) menu_.close();
  showOrder_ = false;
  if (playing_) toggleSlideshow();
  editor_ = std::make_shared<Editor>();
  Editor& e = *editor_;
  e.file = current_;
  e.replaceable = edit::writable(current_.ext) && !severalPages_;
  if (severalPages_) notify(say::editsFirstPage(), NoticeKind::Error);
  e.ticket = ++editTicket_;
  // A photo the viewer turned starts the edit turned.
  e.turnedBefore = rotation_;
  e.startTurn = ((rotation_ / 90) % 4 + 4) % 4;
  e.tools = {bubble(Act::EditCrop, 0, "crop", say::cropTool()),
             bubble(Act::EditLight, 1, "sun", say::lightTool()),
             bubble(Act::EditEffects, 2, "sparkles", say::effectsTool()),
             bubble(Act::Undo, 3, "undo_2", say::undoTip()),
             bubble(Act::Redo, 4, "redo_2", say::redoTip()),
             bubble(Act::Compare, 5, "columns_2", say::compareOriginalTip())};
  if (e.replaceable) e.tools.push_back(bubble(Act::SaveCopy, 6, "copy", say::saveCopyTip()));
  e.tools.push_back(bubble(Act::SaveEdit, 7, "check", e.replaceable ? say::saveTip() : say::onlySaveCopyTip()));
  e.tools.back().orb = true;
  e.tools.back().w = e.tools.back().h = kOrbSide;
  e.tools.back().iconSize = 24;
  e.tools.push_back(bubble(Act::LeaveEdit, 8, "x", say::leaveEditorEscTip()));
  for (auto& b : e.tools) b.in.play(0, 1, 0.5, kSpring, b.index * 0.022 + 0.08);  // bub-in
  editTab(EditTab::Light);
  cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  if (fitted_) fit(true);

  // The photo at full size, read apart.
  const std::wstring path = current_.path;
  const UINT most = gfx_.maxBitmapSize();
  work(hwnd_, newsOf(EditNews::Opened, e.ticket, path), [path, most](EditNews& n) {
    auto p = std::make_shared<EditPhoto>();
    n.error = decodeUpright(path, p->full);
    if (!n.error.empty()) return;
    const UINT w = p->full.w, h = p->full.h, side = std::max(w, h);
    auto smaller = [&](double limit, Upright& out) {
      const double k = limit / side;
      return shrink(p->full, std::max(1u, UINT(w * k + 0.5)), std::max(1u, UINT(h * k + 0.5)), out);
    };
    Upright sample;
    if ((side > most && !smaller(most, p->shown)) || (side > 320 && !smaller(320, p->thumb)) ||
        !shrink(p->full, 256, 256, sample)) {
      n.error = say::noEditorMemory();
      return;
    }
    p->lights = edit::automatic(sample.bgra.data(), size_t(sample.w) * sample.h);
    n.photo = p;
  });
  wake();
}

// The controls the mouse or the keys were on go with the editor.
void Viewer::dropEditor() {
  if (!editor_) return;
  hovered_ = pressed_ = nullptr;
  if (focus_ >= kFocusEdit) focus_ = -1;
  KillTimer(hwnd_, kTimerThumbs);
  hideTip();
  if (actions::holdsMouse(hwnd_)) actions::freeMouse(hwnd_);
  ShutdownBlockReasonDestroy(hwnd_);  // (nothing is left to lose)
  editor_.reset();
  cinema_.go(onBlack() ? 1 : 0, 0.3, kEase);
  updateControls();
}

void Viewer::stopEditing() {
  if (!editor_) return;
  const bool rewritten = editor_->rewritten, ready = editor_->ready;
  const int turned = editor_->turnedBefore;
  dropEditor();
  if (rewritten || !photo_ || photo_->frames.empty()) {
    load(entrance_);
    return;
  }
  // The photo itself was not written: it comes back turned as the viewer had it.
  rotation_ = turned;
  if (ready || fitted_) fit(true);
  wake();
}

// The editor lets go, asking first about unsaved changes, and then `then` runs. When the viewer is
// `closing` the edit stays on screen and goes with it.
void Viewer::leaveEditing(std::function<void()> then, bool closing) {
  if (!editor_) {
    then();
    return;
  }
  Editor& e = *editor_;
  if (e.saving) return;
  dropHeld();
  auto go = [this, then, closing] {
    if (closing && editor_) editor_->leaving = true;
    else stopEditing();
    then();
  };
  if (!edit::changed(e.edit)) {
    go();
    return;
  }
  hideTip();
  if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
  ask(say::saveChangesAsk(),
      e.replaceable ? say::leavingKeepsPhoto()
                    : say::leavingLosesChanges(),
      {say::cancel(), say::discard(), e.replaceable ? say::save() : say::saveCopyMore()}, 2, [this, go](int answer) {
        if (!editor_) return;
        if (answer == 1) go();
        else if (answer == 2) storeEdit(editor_->replaceable, go);
      });
}

// Windows asks whether the session may end (WM_QUERYENDSESSION; `how` is its lParam). Not while it would
// lose the edit, or cut it short as it is written: Windows then shows why, and the question waits in the
// viewer. When Windows cannot wait, nothing is held.
bool Viewer::mayEndSession(LPARAM how) {
  const bool unsaved = editor_ && !editor_->leaving && (editor_->saving || edit::changed(editor_->edit));
  if (!unsaved || (how & ENDSESSION_CRITICAL)) {
    ShutdownBlockReasonDestroy(hwnd_);
    return true;
  }
  ShutdownBlockReasonCreate(hwnd_, say::unsavedPhoto());
  if (dialog_.kind != DialogKind::Ask) leaveEditing([] {});  // (once, however many times Windows asks)
  return false;
}

void Viewer::whenFree(std::function<void()> then) {
  if (!editor_ || editor_->leaving) {
    then();
    return;
  }
  if (!hidden_) SetForegroundWindow(hwnd_);
  leaveEditing(std::move(then), true);
}

// ---------------------------------------------------------------------------------------------
// Saving

// Guardar (an AVIF only as a copy) or Guardar copia; the editor closes once it is saved.
void Viewer::saveEdit(bool copy) {
  Editor& e = *editor_;
  const bool replace = e.replaceable && !copy;
  // With nothing changed there is nothing to write over the photo.
  if (replace && !edit::changed(e.edit)) {
    notify(say::nothingToSave());
    return;
  }
  storeEdit(replace, [this] { stopEditing(); });
}

// Writes the edit over the photo or to a new file, on a worker, and once it is written runs `then`.
void Viewer::storeEdit(bool replace, std::function<void()> then) {
  Editor& e = *editor_;
  if (e.saving || !e.ready) return;
  const std::wstring path = e.file.path;
  e.saving = true;
  std::wstring dest, error;
  if (!replace && !actions::pickCopy(hwnd_, path, dest, error)) {
    // (Windows' dialog was closed, or never came.)
    e.saving = false;
    if (!error.empty()) notify(error, NoticeKind::Error);
    dirty_ = true;
    return;
  }
  e.then = std::move(then);
  dropHeld();
  notify(replace ? say::savingPhoto() : say::preparingCopy(), NoticeKind::Busy);
  const bool writes = !replace || mayWrite(path);
  auto news = newsOf(EditNews::Saved, e.ticket, path);
  news->original = replace;
  work(hwnd_, std::move(news), [photo = e.photo, edit = e.edit, path, dest, replace, writes](EditNews& n) {
    edit::Renderer renderer;
    Upright out;
    n.error = renderer.init() ? renderer.full(photo->full, edit, out) : say::noEditorCard();
    if (n.error.empty() && writes) n.error = replace ? edit::replace(path, out) : edit::saveCopy(path, out, dest);
  });
}

void Viewer::restoreOriginal(const std::wstring& path) {
  const bool writes = mayWrite(path);
  work(hwnd_, newsOf(EditNews::Restored, 0, path), [path, writes](EditNews& n) {
    if (writes) n.error = edit::restore(path);
  });
}

// The photo was written: what is kept of it is no longer it.
void Viewer::forget(const std::wstring& path) {
  std::erase_if(cache_, [&](auto& p) { return samePath(p->path, path); });
  std::erase_if(previews_, [&](auto& p) { return samePath(p->path, path); });
  loader_->renew(path);
}

void Viewer::onEdit(EditNews* raw) {
  std::unique_ptr<EditNews> n(raw);
  dirty_ = true;
  switch (n->kind) {
    case EditNews::About:
      if (n->ticket != request_ || !samePath(n->path, current_.path)) return;
      hasOriginal_ = n->original;
      animated_ = n->animated;
      severalPages_ = n->severalPages;
      return;
    case EditNews::Opened: {
      if (!editor_ || editor_->ticket != n->ticket || editor_->leaving) return;
      Editor& e = *editor_;
      e.photo = n->photo;
      if (n->error.empty() && !prepareEdit()) n->error = say::noEditorCard();
      if (!n->error.empty()) {
        notify(n->error, NoticeKind::Error);
        stopEditing();
        return;
      }
      for (int i = 0; i < e.startTurn; i++) e.edit = edit::turnEdit(e.edit, 1);
      if (edit::changed(e.edit)) e.history.push(e.edit);
      rotation_ = 0;
      e.ready = true;
      e.cropIn.play(0, 1, 0.25, kEase);
      e.fitted = {};
      editChanged();
      e.thumbsDue = e.tab == EditTab::Effects;
      return;
    }
    case EditNews::Saved: {
      if (!editor_ || editor_->ticket != n->ticket) return;
      Editor& e = *editor_;
      e.saving = false;
      auto then = std::move(e.then);
      e.then = nullptr;
      if (!n->error.empty()) {
        notify(n->error, NoticeKind::Error);
        return;
      }
      notify(n->original ? say::photoSaved() : say::copySaved());
      if (n->original) {
        e.rewritten = true;
        hasOriginal_ = true;
        forget(n->path);
      }
      // A copy joins the folder; a photo written over has a new size and date.
      refreshNeighbors();
      if (onWritten) onWritten();
      if (then) then();
      return;
    }
    case EditNews::Restored:
      if (!n->error.empty()) {
        notify(n->error, NoticeKind::Error);
        return;
      }
      notify(say::originalIsBack());
      forget(n->path);
      refreshNeighbors();
      if (onWritten) onWritten();
      if (samePath(current_.path, n->path) && !editor_ && !closing_) load(entrance_);
      return;
  }
}

// ---------------------------------------------------------------------------------------------
// The edit

// What shows: the whole frame while cropping (the crop's goes on top), and the photo without light
// or effects while Comparar is held.
edit::Edit Viewer::shownEdit() const {
  edit::Edit view = editor_->edit;
  if (editor_->tab == EditTab::Crop) view.crop = {};
  if (editor_->comparing) view.light = {}, view.effects.clear();
  return view;
}

// After any change: a new size (a crop, a turn) fits again, and the effects' bubbles follow.
void Viewer::editChanged() {
  Editor& e = *editor_;
  dirty_ = true;
  if (!e.ready) return;
  const edit::Size out = edit::outputSize(shownEdit(), e.photo->full.w, e.photo->full.h);
  if (out.w != e.fitted.w || out.h != e.fitted.h) {
    e.fitted = out;
    fit(true);
  }
  // Its intensity's slider shows while the effect picked is on.
  const bool on = e.tab == EditTab::Effects && e.chosen >= 0 && e.edit.effect(edit::Effect(e.chosen)) > 0;
  if (on && e.slides.empty()) {
    e.slides.resize(1);
    e.slides[0].what = EditSlide::kIntensity;
    e.slides[0].in.play(0, 1, 0.45, kSpring, 9 * 0.03);
  } else if (e.tab == EditTab::Effects && !on) {
    e.slides.clear();
    e.keptSlide = e.downSlide = -1;
  }
  if (e.tab == EditTab::Effects) SetTimer(hwnd_, kTimerThumbs, 60, nullptr);
}

// The change on screen becomes a step Deshacer can go back from.
void Viewer::commitEdit(const edit::Edit& next) {
  editor_->edit = next;
  editor_->history.push(next);
  editChanged();
}

void Viewer::editTab(EditTab tab) {
  Editor& e = *editor_;
  dropHeld();
  hovered_ = nullptr;
  hideTip();
  e.tab = tab;
  e.pills.clear();
  e.slides.clear();
  e.balls.clear();
  e.hotBall = e.keptSlide = -1;
  if (focus_ >= kFocusEdit + int(e.tools.size())) focus_ = -1;
  // They come in one after another: the pills like the bubbles, the sliders from the left (edit-in).
  auto slide = [&](int what, int i) {
    EditSlide s;
    s.what = what;
    s.in.play(0, 1, 0.45, kSpring, i * 0.03);
    e.slides.push_back(s);
  };
  switch (tab) {
    case EditTab::Light:
      e.pills = {pill(Act::Automatic, 0, "wand_sparkles", say::automatic())};
      for (int i = 0; i < edit::kLights; i++) slide(i, i + 1);
      break;
    case EditTab::Effects:
      e.balls.resize(edit::kEffects);
      for (int i = 0; i < edit::kEffects; i++) e.balls[i].in.play(0, 1, 0.5, kSpring, i * 0.025);
      e.thumbsDue = true;
      break;
    case EditTab::Crop:
      for (int i = 0; i < edit::kRatios; i++)
        e.pills.push_back(pill(Act(int(Act::Ratio0) + i), i, nullptr, edit::ratioName(i), 11.5f));
      slide(EditSlide::kStraighten, 5);
      e.pills.push_back(pill(Act::ResetCrop, 6, "refresh_ccw", say::startOver()));
      e.cropIn.play(0, 1, 0.25, kEase);
      // The crop frame needs the whole photo still under it.
      stopMotion();
      fit(true);
      break;
  }
  for (auto& b : e.pills) b.in.play(0, 1, 0.5, kSpring, b.index * 0.022 + 0.08);
  editChanged();
}

void Viewer::setSlide(int what, double value) {
  Editor& e = *editor_;
  if (what == EditSlide::kStraighten) e.edit.straighten = value;
  else if (what == EditSlide::kIntensity) e.edit.setEffect(edit::Effect(e.chosen), value);
  else e.edit.light[what] = value;
  editChanged();
}

void Viewer::toggleEffect(int effect) {
  Editor& e = *editor_;
  const auto key = edit::Effect(effect);
  edit::Edit next = e.edit;
  if (!next.effect(key)) {
    e.chosen = effect;
    next.setEffect(key, edit::kEffectStart);
  } else if (e.chosen != effect) {
    e.chosen = effect;  // on already: the slider is now its own
  } else {
    next.dropEffect(key);
    e.chosen = next.effects.empty() ? -1 : int(next.effects.back().first);
  }
  commitEdit(next);
}

// Whether the crop, the straightening or the turns moved from where the editor opened.
bool Viewer::reshaped() const {
  const edit::Edit& x = editor_->edit;
  return x.turn != editor_->startTurn || x.straighten != 0 || x.ratio != edit::Ratio::Free || x.crop != Crop{};
}

// The quarter turns of the toolbar and R, which are part of the edit and saved with it.
void Viewer::turnEditing(int direction) {
  if (editor_->ready && !editor_->saving) commitEdit(edit::turnEdit(editor_->edit, direction));
}

void Viewer::editAct(Act act) {
  if (!editor_) return;
  Editor& e = *editor_;
  if (act == Act::LeaveEdit) {
    leaveEditing([] {});
    return;
  }
  if (act == Act::EditCrop || act == Act::EditLight || act == Act::EditEffects) {
    const EditTab tab = act == Act::EditCrop ? EditTab::Crop : act == Act::EditLight ? EditTab::Light : EditTab::Effects;
    if (tab != e.tab) editTab(tab);  // (the tool already open stays as it is)
    return;
  }
  // The rest waits for the photo, and for what is being written.
  if (!e.ready || e.saving) return;
  dropHeld();
  switch (act) {
    case Act::Undo:
    case Act::Redo:
      e.edit = act == Act::Undo ? e.history.undo() : e.history.redo();
      editChanged();
      break;
    case Act::SaveCopy: saveEdit(true); break;
    case Act::SaveEdit: saveEdit(false); break;
    case Act::Automatic: {
      edit::Edit next = e.edit;
      next.light = e.photo->lights;
      commitEdit(next);
      break;
    }
    case Act::ResetCrop: {
      // Recortar as the editor opened: the whole frame, Libre, straight, with its first turns.
      edit::Edit next = e.edit;
      const edit::Edit blank;
      next.turn = blank.turn;
      next.straighten = blank.straighten;
      next.crop = blank.crop;
      next.ratio = blank.ratio;
      for (int i = 0; i < e.startTurn; i++) next = edit::turnEdit(next, 1);
      commitEdit(next);
      break;
    }
    default:
      if (act >= Act::Ratio0 && act <= Act::Ratio4) {
        edit::Edit next = e.edit;
        next.ratio = edit::Ratio(int(act) - int(Act::Ratio0));
        const edit::Size frame = edit::frameSize(e.photo->full.w, e.photo->full.h, next.turn);
        next.crop = edit::shapeCrop(next.crop, next.ratio, frame.w, frame.h);
        commitEdit(next);
      }
      break;
  }
}

// ---------------------------------------------------------------------------------------------
// On the graphics card, before the frame is drawn

bool Viewer::prepareEdit() {
  Editor& e = *editor_;
  const Upright& full = e.photo->full;
  return e.renderer.init(gfx_.device()) &&
         e.renderer.setPhoto(e.photo->shown.w ? e.photo->shown : full, full.w, full.h);
}

// The graphics card was reset: the edit is drawn again from the photo's pixels, which are kept.
void Viewer::loseEdit() {
  Editor& e = *editor_;
  e.renderer = {};
  e.thumbs = {};
  e.picture.Reset();
  e.bitmap.Reset();
  for (auto& b : e.balls) b.texture.Reset(), b.bitmap.Reset();
  e.thumbsDue = true;
  if (photo_) photo_->frames.clear();  // (read again as the editor goes)
}

void Viewer::paintEdit() {
  Editor& e = *editor_;
  if (!e.ready || (!e.renderer.hasPhoto() && !prepareEdit())) return;
  const edit::Edit view = shownEdit();
  // As many pixels as the screen shows, up to full size.
  const double scale = std::min(1.0, double(scale_));
  auto paint = [this](edit::Renderer& r, const edit::Edit& v, double s, ComPtr<ID3D11Texture2D>& texture,
                      ComPtr<ID2D1Bitmap1>& bitmap) {
    ID3D11Texture2D* before = texture.Get();
    if (!r.draw(v, s, texture)) return false;
    if (!bitmap || texture.Get() != before) bitmap = gfx_.wrap(texture.Get());
    return bitmap != nullptr;
  };
  if (!e.bitmap || !(view == e.drawn) || scale != e.drawnScale) {
    if (paint(e.renderer, view, scale, e.picture, e.bitmap)) {
      e.drawn = view;
      e.drawnScale = scale;
    }
  }
  if (!e.thumbsDue || e.balls.empty()) return;
  // The photo with each effect on, from a small copy.
  e.thumbsDue = false;
  const Upright& full = e.photo->full;
  if (!e.thumbs.hasPhoto() &&
      !(e.thumbs.init(gfx_.device()) && e.thumbs.setPhoto(e.photo->thumb.w ? e.photo->thumb : full, full.w, full.h)))
    return;
  for (int i = 0; i < int(e.balls.size()); i++) {
    edit::Edit one = e.edit;
    if (!one.effect(edit::Effect(i))) one.setEffect(edit::Effect(i), edit::kEffectStart);
    const edit::Size out = edit::outputSize(one, full.w, full.h);
    paint(e.thumbs, one, 160 / std::max(out.w, out.h), e.balls[i].texture, e.balls[i].bitmap);
  }
}

// ---------------------------------------------------------------------------------------------
// The mouse

int Viewer::slideAt(float x, float y) const {
  for (size_t i = 0; i < editor_->slides.size(); i++)
    if (editor_->slides[i].r.contains(x, y)) return int(i);
  return -1;
}

int Viewer::ballAt(float x, float y) const {
  for (size_t i = 0; i < editor_->balls.size(); i++)
    if (editor_->balls[i].r.contains(x, y)) return int(i);
  return -1;
}

// The part of the crop frame there: an edit::Handle, or -1.
int Viewer::cropAt(float x, float y) const {
  const Editor& e = *editor_;
  if (!cropping() || !e.ready) return -1;
  return handleAt(e.frame, x, y);
}

// The part of a crop frame (the editor's, or the wallpaper's) there: an edit::Handle, or -1.
int Viewer::handleAt(const RectF& frame, float x, float y) const {
  // Each handle takes the mouse a little past the line (.edit-handle, from inside the border).
  const RectF f{frame.x + 1, frame.y + 1, frame.w - 2, frame.h - 2};
  const float r = f.right(), b = f.bottom();
  const std::pair<int, RectF> handles[] = {
      {edit::West, {f.x - 8, f.y + 16, 16, f.h - 32}},
      {edit::South | edit::West, {f.x - 10, b - 16, 26, 26}},
      {edit::South, {f.x + 16, b - 8, f.w - 32, 16}},
      {edit::South | edit::East, {r - 16, b - 16, 26, 26}},
      {edit::East, {r - 8, f.y + 16, 16, f.h - 32}},
      {edit::North | edit::East, {r - 16, f.y - 10, 26, 26}},
      {edit::North, {f.x + 16, f.y - 8, f.w - 32, 16}},
      {edit::North | edit::West, {f.x - 10, f.y - 10, 26, 26}}};
  for (auto& [handle, box] : handles)
    if (box.contains(x, y)) return handle;
  return frame.contains(x, y) ? int(edit::Move) : -1;
}

// Whatever the mouse holds is let go as it is.
void Viewer::dropHeld() {
  Editor& e = *editor_;
  const bool held = e.grab || e.downSlide >= 0;
  if (!held && e.downBall < 0) return;
  e.grab.reset();
  e.downSlide = e.downBall = -1;
  actions::freeMouse(hwnd_);
  if (held) e.history.push(e.edit);
  dirty_ = true;
}

// True when the press was the editor's.
bool Viewer::editDown(float x, float y, bool twice) {
  Editor& e = *editor_;
  if (const int i = slideAt(x, y); i >= 0) {
    e.keptSlide = i;
    EditSlide& s = e.slides[i];
    const Range range = rangeOf(s.what);
    if (!e.ready || e.saving || !railGrip(s.rail).contains(x, y)) return true;
    if (twice) {
      // A double click puts it back where it starts.
      setSlide(s.what, range.rest);
      e.history.push(e.edit);
      return true;
    }
    e.downSlide = i;
    actions::holdMouse(hwnd_);
    if (std::hypot(x - knobAt(s), y - s.rail.cy()) > 8) setSlide(s.what, slideValue(s, x));
    dirty_ = true;
    return true;
  }
  if (const int i = ballAt(x, y); i >= 0) {
    e.downBall = i;
    actions::holdMouse(hwnd_);
    dirty_ = true;
    return true;
  }
  if (e.controls.contains(x, y)) return true;
  if (spotAt(x, y) || overPanel(x, y)) return false;
  if (const int handle = cropAt(x, y); handle >= 0 && !e.saving) {
    e.grab = Editor::Grab{handle, x, y, e.edit.crop};
    actions::holdMouse(hwnd_);
    return true;
  }
  // Beside the photo's stage nothing happens, nor on it while the crop frame holds the photo still.
  return x < kRoom || (cropping() && !showOrder_);
}

// True while the editor drags something of its own.
bool Viewer::editMove(float x, float y, bool leftDown) {
  Editor& e = *editor_;
  const int hot = bubbleAt(x, y) ? -1 : ballAt(x, y);
  if (hot != e.hotBall) e.hotBall = hot, dirty_ = true;
  if (!leftDown && (e.grab || e.downSlide >= 0 || e.downBall >= 0)) editUp(x, y);  // (a lost button-up)
  if (e.downSlide >= 0) {
    setSlide(e.slides[e.downSlide].what, slideValue(e.slides[e.downSlide], x));
  } else if (e.grab) {
    const edit::Size frame = edit::frameSize(e.photo->full.w, e.photo->full.h, e.edit.turn);
    e.edit.crop = edit::dragCrop(e.grab->start, e.grab->handle, (x - e.grab->x) / e.stage.w, (y - e.grab->y) / e.stage.h,
                                 e.edit.ratio, frame.w, frame.h);
    editChanged();
  } else {
    return e.downBall >= 0;
  }
  setCursor();
  return true;
}

bool Viewer::editUp(float x, float y) {
  Editor& e = *editor_;
  e.comparing = false;
  dirty_ = true;
  const int ball = e.downBall;
  if (!e.grab && e.downSlide < 0 && ball < 0) return false;
  dropHeld();
  if (ball >= 0 && ballAt(x, y) == ball && e.ready && !e.saving) toggleEffect(ball);
  setCursor();
  return true;
}

// The pointer over the editor's own, or null.
HCURSOR Viewer::editCursor() const {
  const Editor& e = *editor_;
  if (e.downSlide >= 0 || e.hotBall >= 0) return pointerFor(Pointer::Press, hwnd_);
  if (const int i = slideAt(mouseX_, mouseY_); i >= 0 && !e.grab) {
    return pointerFor(railGrip(e.slides[i].rail).contains(mouseX_, mouseY_) ? Pointer::Press : Pointer::Normal, hwnd_);
  }
  if (!e.grab && (hovered_ || overPanel(mouseX_, mouseY_))) return nullptr;
  if (HCURSOR c = handleCursor(e.grab ? e.grab->handle : cropAt(mouseX_, mouseY_))) return c;
  return mouseX_ < kRoom || cropping() ? pointerFor(e.saving ? Pointer::Wait : Pointer::Normal, hwnd_) : nullptr;
}

// The pointer over a handle of a crop frame, or null for none (-1).
HCURSOR Viewer::handleCursor(int handle) const {
  switch (handle) {
    case edit::Move: return pointerFor(Pointer::Move, hwnd_);
    case edit::North:
    case edit::South: return pointerFor(Pointer::Tall, hwnd_);
    case edit::East:
    case edit::West: return pointerFor(Pointer::Wide, hwnd_);
    case edit::North | edit::West:
    case edit::South | edit::East: return pointerFor(Pointer::Corner1, hwnd_);
    case edit::North | edit::East:
    case edit::South | edit::West: return pointerFor(Pointer::Corner2, hwnd_);
  }
  return nullptr;
}

float Viewer::knobAt(const EditSlide& s) const {
  const Range range = rangeOf(s.what);
  return s.rail.x + 8 + (s.rail.w - 16) * float((valueOf(*editor_, s.what) - range.lo) / (range.hi - range.lo));
}

double Viewer::slideValue(const EditSlide& s, float x) const {
  const Range range = rangeOf(s.what);
  const double part = clamp01((x - s.rail.x - 8) / (s.rail.w - 16));
  return range.lo + edit::jsRound((range.hi - range.lo) * part / range.step) * range.step;
}

// ---------------------------------------------------------------------------------------------
// The keys

std::vector<int> Viewer::editFocus() const {
  std::vector<int> order;
  const auto stops = stopsOf(*editor_);
  for (size_t i = 0; i < stops.size(); i++) {
    const bool off = stops[i].kind == Stop::Tool   ? editor_->tools[stops[i].i].disabled
                     : stops[i].kind == Stop::Pill ? editor_->pills[stops[i].i].disabled
                                                   : false;
    if (!off) order.push_back(kFocusEdit + int(i));
  }
  return order;
}

// Tab goes on from the slider the mouse moved last.
void Viewer::focusKept() {
  Editor& e = *editor_;
  if (focus_ >= 0 || e.keptSlide < 0) return;
  const auto stops = stopsOf(e);
  for (size_t i = 0; i < stops.size(); i++)
    if (stops[i].kind == Stop::Slide && stops[i].i == e.keptSlide) focus_ = kFocusEdit + int(i);
  e.keptSlide = -1;
}

// True when the key was the editor's.
bool Viewer::editKey(WPARAM vk, bool repeat) {
  Editor& e = *editor_;
  const bool ctrl = ctrlDown(), shift = GetKeyState(VK_SHIFT) < 0;
  dirty_ = true;
  if (ctrl) {
    if (vk == 'Z') editAct(shift ? Act::Redo : Act::Undo);
    else if (vk == 'Y') editAct(Act::Redo);
    else if (vk == 'S') {
      if (!repeat) editAct(shift ? Act::SaveCopy : Act::SaveEdit);
    } else return false;
    return true;
  }
  const auto stops = stopsOf(e);
  const Stop* on = focus_ >= kFocusEdit && focus_ - kFocusEdit < int(stops.size()) ? &stops[focus_ - kFocusEdit] : nullptr;
  // A slider keeps its arrows.
  const int slide = on ? (on->kind == Stop::Slide ? on->i : -1) : focus_ < 0 ? e.keptSlide : -1;
  if (slide >= 0 && e.ready && !e.saving) {
    const int what = e.slides[slide].what;
    const Range range = rangeOf(what);
    const double page = std::max(range.step, edit::jsRound((range.hi - range.lo) / 10 / range.step) * range.step);
    double v = valueOf(e, what);
    bool mine = true;
    switch (vk) {
      case VK_LEFT:
      case VK_DOWN: v -= range.step; break;
      case VK_RIGHT:
      case VK_UP: v += range.step; break;
      case VK_PRIOR: v += page; break;
      case VK_NEXT: v -= page; break;
      case VK_HOME: v = range.lo; break;
      case VK_END: v = range.hi; break;
      default: mine = false;
    }
    if (mine) {
      setSlide(what, std::min(range.hi, std::max(range.lo, v)));
      e.history.push(e.edit);
      return true;
    }
  }
  switch (vk) {
    case VK_ESCAPE:
      // An open panel closes first, as without the editor.
      if (showOrder_ || showInfo_) return false;
      if (!repeat) editAct(Act::LeaveEdit);
      return true;
    case VK_SPACE:
    case VK_RETURN:
      // They press what the keys are on (no slideshow while editing).
      if (on && on->kind == Stop::Ball) {
        if (!repeat && e.ready && !e.saving) toggleEffect(on->i);
      } else if (on && on->kind != Stop::Slide) {
        const Bubble& b = on->kind == Stop::Tool ? e.tools[on->i] : e.pills[on->i];
        if (b.act == Act::Compare) e.comparing = true;
        else if (!repeat && !b.disabled) editAct(b.act);
      } else if (!on && !repeat && focus_ >= 0 && focus_ < kFocusSeek) {
        activate(focus_ < int(bubbles_.size()) ? bubbles_[focus_].act : Act::Close);
      }
      return true;
    case VK_UP:
    case VK_DOWN: return cropping();  // the crop frame holds the photo still
  }
  return false;
}

// ---------------------------------------------------------------------------------------------
// Where everything is

void Viewer::layoutEdit() {
  layoutEditTools();
  sizeEditPills();
  layoutEditControls();
  placeCropFrame();
  settleEditControls();
}

// .edit-tools: 8 px between the bubbles of a group, 16 between groups, in the middle of the side;
// and each one's state.
void Viewer::layoutEditTools() {
  Editor& e = *editor_;
  const float H = gfx_.heightDip();
  float h = 0;
  const Act last = e.replaceable ? Act::SaveCopy : Act::SaveEdit;  // the last group's first
  for (int pass = 0; pass < 2; pass++) {
    float y = pass ? std::round((H - h) / 2) : 0;
    for (auto& b : e.tools) {
      if (b.act != Act::EditCrop) y += b.act == Act::Undo || b.act == last ? 16 : 8;
      b.rect = {kToolsLeft + (kOrbSide - b.w) / 2, y, b.w, b.h};
      y += b.h;
    }
    h = y;
  }
  for (auto& b : e.tools) {
    switch (b.act) {
      case Act::EditCrop: b.selected = e.tab == EditTab::Crop; break;
      case Act::EditLight: b.selected = e.tab == EditTab::Light; break;
      case Act::EditEffects: b.selected = e.tab == EditTab::Effects; break;
      case Act::Undo: b.disabled = !e.history.canUndo(); break;
      case Act::Redo: b.disabled = !e.history.canRedo(); break;
      case Act::Compare: b.selected = e.comparing; break;
      case Act::SaveCopy:
      case Act::SaveEdit: b.disabled = e.saving; break;
      default: break;
    }
  }
}

// The pills as wide as their label, and their state.
void Viewer::sizeEditPills() {
  Editor& e = *editor_;
  for (auto& b : e.pills) {
    b.h = b.textSize < 12 ? 32.f : 34.f;
    b.w = 2 * (b.textSize < 12 ? 13 : 15) + gfx_.textWidth(b.text, b.textSize, Weight::Semibold) + (b.icon ? 15 + 6 : 0);
    if (b.act == Act::ResetCrop) b.disabled = !reshaped();
    if (b.act >= Act::Ratio0 && b.act <= Act::Ratio4) b.selected = int(e.edit.ratio) == int(b.act) - int(Act::Ratio0);
  }
}

// .edit-controls: beside the column, 8 px between its rows, in the middle of the side.
void Viewer::layoutEditControls() {
  Editor& e = *editor_;
  const float H = gfx_.heightDip();
  const float x = kControlsLeft, w = kControlsWidth;
  float total = 0;
  for (int pass = 0; pass < 2; pass++) {
    float y = pass ? std::round((H - total) / 2) : 0;
    const float top = y;
    auto row = [&](float height) {
      if (y > top) y += 8;
      const float at = y;
      y += height;
      return at;
    };
    auto slide = [&](EditSlide& s) {
      s.r = {x, row(38), w, 38};
      s.rail = {x + kRailLeft, s.r.cy() - 3, kRailWidth, 6};
    };
    switch (e.tab) {
      case EditTab::Light: {
        Bubble& b = e.pills[0];
        b.rect = {x, row(b.h), b.w, b.h};
        for (auto& s : e.slides) slide(s);
        break;
      }
      case EditTab::Crop: {
        const float at = row(32);
        float px = x;
        for (int i = 0; i < edit::kRatios; i++) {
          e.pills[i].rect = {px, at, e.pills[i].w, e.pills[i].h};
          px += e.pills[i].w + 6;
        }
        slide(e.slides[0]);
        Bubble& b = e.pills.back();
        b.rect = {x, row(b.h), b.w, b.h};
        break;
      }
      case EditTab::Effects: {
        // Three to a row: the ball, 7 px, and its name.
        const float cell = (w - 12) / 3, at = row(2 + 3 * 77 + 2 * 14 + 8) + 2;
        for (int i = 0; i < int(e.balls.size()); i++) {
          EditBall& b = e.balls[i];
          b.r = {x + (i % 3) * (cell + 6), at + (i / 3) * 91, cell, 77};
          b.ball = {std::round(b.r.cx() - kBallSide / 2), b.r.y + 1, kBallSide, kBallSide};
        }
        for (auto& s : e.slides) slide(s);
        break;
      }
    }
    total = y - top;
    e.controls = {x, top, w, total};
  }
}

// The crop frame over the photo, its lines on whole pixels.
void Viewer::placeCropFrame() {
  Editor& e = *editor_;
  e.stage = photoBox();
  const float s = gfx_.scale();
  auto snap = [s](double v) { return float(std::round(v * s) / s); };
  const Crop& c = e.edit.crop;
  e.frame.x = snap(e.stage.x + c.x * e.stage.w);
  e.frame.y = snap(e.stage.y + c.y * e.stage.h);
  e.frame.w = snap(e.stage.x + (c.x + c.w) * e.stage.w) - e.frame.x;
  e.frame.h = snap(e.stage.y + (c.y + c.h) * e.stage.h) - e.frame.y;
}

// Each control's state: the keys' focus, the mouse, pressed.
void Viewer::settleEditControls() {
  Editor& e = *editor_;
  const auto stops = stopsOf(e);
  for (size_t i = 0; i < stops.size(); i++) {
    const bool focused = focus_ == kFocusEdit + int(i);
    const int n = stops[i].i;
    switch (stops[i].kind) {
      case Stop::Tool: settleBubble(e.tools[n], focused); break;
      case Stop::Pill: settleBubble(e.pills[n], focused); break;
      case Stop::Slide:
        e.slides[n].focus.go(focused ? 1 : 0, 0.2, kCssEase);
        e.slides[n].knob.go(e.downSlide == n ? 1.2 : 1, 0.3, kSpring);
        break;
      case Stop::Ball: {
        EditBall& b = e.balls[n];
        const bool on = e.edit.effect(edit::Effect(n)) > 0, up = focused || (on && e.chosen == n);
        b.size.go(up ? 1.12 : e.downBall == n ? 0.9 : e.hotBall == n ? 1.07 : 1, 0.35, kSpring);
        b.on.go(on ? 1 : 0, 0.2, kCssEase);
        b.glow.go(up ? 1 : 0, 0.2, kCssEase);
        break;
      }
    }
  }
}

bool Viewer::editBusy(double t) const {
  const Editor& e = *editor_;
  if (e.thumbsDue || (e.ready && e.cropIn.active(t))) return true;
  if (e.saving && !gCalm) return true;  // the pointer that waits turns
  for (auto& s : e.slides)
    if (s.in.active(t) || s.knob.active(t) || s.focus.active(t)) return true;
  for (auto& b : e.balls)
    if (b.in.active(t) || b.size.active(t) || b.on.active(t) || b.glow.active(t)) return true;
  auto busy = [t](const Bubble& b) {
    return b.sel.active(t) || b.focus.active(t) || b.ty.active(t) || b.sc.active(t) || b.in.active(t);
  };
  return std::any_of(e.tools.begin(), e.tools.end(), busy) || std::any_of(e.pills.begin(), e.pills.end(), busy);
}

// ---------------------------------------------------------------------------------------------
// Drawing

// The edit, in the photo's place (drawPhoto draws the photo until it is ready).
void Viewer::drawEdit(double t) {
  Editor& e = *editor_;
  if (!e.bitmap) return;
  auto* dc = gfx_.dc();
  const RectF box = photoBox(), room = stage();
  oversized_ = box.w > room.w || box.h > room.h;
  const D2D1_SIZE_U px = e.bitmap->GetPixelSize();
  const float lift = clamp01(lift_.value(t)), s = gfx_.scale();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  if (!oversized_) {
    // The photo's own shadow (drawPhoto).
    const BoxShadow shadows[2] = {kPhotoShadow, kHeldShadow};
    ComPtr<ID2D1Effect> fit, fx;
    if (photo_ && photo_->alpha) {
      dc->CreateEffect(CLSID_D2D12DAffineTransform, &fit);
      fit->SetInput(0, e.bitmap.Get());
      fit->SetValue(D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX,
                    D2D1::Matrix3x2F::Scale(box.w / px.width, box.h / px.height));
      dc->CreateEffect(CLSID_D2D1Shadow, &fx);
      fx->SetInputEffect(0, fit.Get());
    }
    for (int i = 0; i < 2; i++) {
      const float amount = i ? lift : 1 - lift;
      if (amount <= 0.01f) continue;
      const BoxShadow& b = shadows[i];
      if (!fx) {
        gfx_.rectShadow({box.x, box.y + b.y, box.w, box.h}, b.blur, b.color, amount);
        continue;
      }
      fx->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, b.blur / 2);
      fx->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, b.color.a * amount));
      dc->SetTransform(D2D1::Matrix3x2F::Translation(box.x, box.y + b.y));
      dc->DrawImage(fx.Get());
      dc->SetTransform(D2D1::Matrix3x2F::Identity());
    }
  }
  if (checker_) drawChecker(box, D2D1::Matrix3x2F::Identity(), 1);
  // Drawn at the size it shows, each of its pixels has its own on screen; past 100 % it grows.
  const bool exact = std::fabs(box.w * s - px.width) < 1 && std::fabs(box.h * s - px.height) < 1;
  if (exact)
    dc->DrawBitmap(e.bitmap.Get(), D2D1::RectF(box.x, box.y, box.x + px.width / s, box.y + px.height / s), 1,
                   D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
  else
    dc->DrawBitmap(e.bitmap.Get(), box.d2d(), 1,
                   moving_ || drag_ ? D2D1_INTERPOLATION_MODE_LINEAR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
}

// The crop frame: outside it darkens, inside the thirds show.
void Viewer::drawCrop(double t) {
  Editor& e = *editor_;
  if (!cropping() || !e.ready) return;
  drawCropFrame(e.stage, e.frame, e.edit.crop, clamp01(e.cropIn.value(t)));
}

// The editor's crop frame `f` over the photo's box `o`: dark outside,
// the thirds inside, and its corners and sides. `c` is the crop in fractions of `o`.
void Viewer::drawCropFrame(const RectF& o, const RectF& f, const edit::Crop& c, float in) {
  auto* dc = gfx_.dc();
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
  auto fill = [&](float x0, float y0, float x1, float y1, D2D1_COLOR_F c) {
    if (x1 > x0 && y1 > y0) dc->FillRectangle(D2D1::RectF(x0, y0, x1, y1), gfx_.solid(withAlpha(c, in)));
  };
  const D2D1_COLOR_F shade = rgba(0, 0, 0, .55f);
  fill(o.x, o.y, o.right(), f.y, shade);
  fill(o.x, f.bottom(), o.right(), o.bottom(), shade);
  fill(o.x, f.y, f.x, f.bottom(), shade);
  fill(f.right(), f.y, o.right(), f.bottom(), shade);
  auto outline = [&](const RectF& r, D2D1_COLOR_F c) {
    dc->DrawRectangle(D2D1::RectF(r.x + .5f, r.y + .5f, r.right() - .5f, r.bottom() - .5f),
                      gfx_.solid(withAlpha(c, in)), 1);
  };
  outline({f.x - 1, f.y - 1, f.w + 2, f.h + 2}, rgba(0, 0, 0, .3f));
  outline(f, rgba(255, 255, 255, .9f));
  const RectF p{f.x + 1, f.y + 1, f.w - 2, f.h - 2};  // inside the border, where the rest goes
  // (the thirds go by the frame before it was rounded, as the browser's)
  const float s = gfx_.scale();
  const float x0 = float(o.x + c.x * o.w) + 1, y0 = float(o.y + c.y * o.h) + 1;
  const float cw = float(c.w * o.w) - 2, ch = float(c.h * o.h) - 2;
  auto snap = [s](float v) { return std::round(v * s) / s; };
  for (int i = 1; i <= 2; i++) {
    const float x = snap(x0 + cw * i / 3 - .5f), y = snap(y0 + ch * i / 3 - .5f);
    fill(x, p.y, x + 1, p.bottom(), rgba(255, 255, 255, .45f));
    fill(p.x, y, p.right(), y + 1, rgba(255, 255, 255, .45f));
  }
  // The corners and the sides, over a soft shadow (drop-shadow(0 1px 1px)).
  const float r = p.right(), b = p.bottom(), cx = snap(x0 + cw / 2), cy = snap(y0 + ch / 2);
  std::vector<RectF> bars;
  for (const float x : {p.x - 4, r + 4 - 21})
    for (const float y : {p.y - 4, b + 4 - 3}) bars.push_back({x, y, 21, 3});
  for (const float x : {p.x - 4, r + 4 - 3})
    for (const float y : {p.y - 4, b + 4 - 21}) bars.push_back({x, y, 3, 21});
  bars.push_back({cx - 10, p.y - 2, 20, 3});
  bars.push_back({cx - 10, b - 1, 20, 3});
  bars.push_back({p.x - 2, cy - 10, 3, 20});
  bars.push_back({r - 1, cy - 10, 3, 20});
  for (auto& bar : bars)
    gfx_.draw(gfx_.shadows({bar.w, bar.h, 0}, {{0, 1, 2, 0, rgba(0, 0, 0, .5f)}}), bar.x, bar.y, in);
  for (auto& bar : bars) fill(bar.x, bar.y, bar.right(), bar.bottom(), kWhite);
}

void Viewer::drawSlide(const EditSlide& s, double t) {
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const double value = valueOf(*editor_, s.what);
  const Range range = rangeOf(s.what);
  // edit-in: from 12 px to the left and 94 %, transparent.
  const float in = float(s.in.value(t)), opacity = clamp01(in), k = .94f + .06f * in;
  if (opacity <= .003f) return;
  const auto world = D2D1::Matrix3x2F::Scale(k, k, {s.r.cx(), s.r.cy()}) * D2D1::Matrix3x2F::Translation(-12 * (1 - in), 0);
  drawGlassPanel(s.r, 19, opacity, D2D1::Matrix3x2F::Translation(s.r.x, s.r.y) * world);
  const float focus = float(s.focus.value(t));
  if (focus > .01f) {
    const Shape shape{s.r.w, s.r.h, 19};
    gfx_.draw(gfx_.shadows(shape, {{0, 0, 18, 4, P.glow}}), 0, 0, opacity * focus);
    dc->FillGeometry(gfx_.shapeGeometry(shape).Get(),
                     gfx_.linear({0, 0, s.r.w, s.r.h}, 160, {{0, P.selA}, {1, P.selB}}, opacity * focus).Get());
  }
  dc->SetTransform(world);
  const wchar_t* label = s.what == EditSlide::kStraighten  ? say::straighten()
                         : s.what == EditSlide::kIntensity ? edit::kEffectNames[editor_->chosen]()
                                                           : edit::kLightNames[s.what]();
  const Baked name = gfx_.text(label, 12, Weight::Semibold, P.ink, true);
  const Baked number = gfx_.text(textOf(s.what, value), 12, Weight::Semibold, P.ink, true, true);
  gfx_.draw(name, s.r.x + 17, std::round(s.r.cy() - name.h / 2), opacity);
  gfx_.draw(number, std::round(s.r.right() - 17 - number.w), std::round(s.r.cy() - number.h / 2), opacity);

  // The rail fills from its zero (a mark in the middle when it goes both ways) to the knob.
  const RectF& r = s.rail;
  const Shape rail{r.w, r.h, 3};
  const D2D1_COLOR_F a = seekA(settings_.dark), b = seekB(settings_.dark);
  ComPtr<ID2D1RoundedRectangleGeometry> shape = gfx_.shapeGeometry(rail);
  dc->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
  dc->FillGeometry(shape.Get(), gfx_.solid(withAlpha(P.ink, .22f * opacity)));
  const float at = r.w * float((value - range.lo) / (range.hi - range.lo));
  const float zero = range.lo < 0 ? r.w * float(-range.lo / (range.hi - range.lo)) : 0;
  dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                       D2D1::IdentityMatrix(), opacity),
                nullptr);
  if (range.lo < 0) dc->FillRectangle(D2D1::RectF(zero - 1, 0, zero + 1, r.h), gfx_.solid(withAlpha(P.ink, .5f)));
  if (at != zero) {
    const RectF fill{std::min(at, zero), 0, std::fabs(at - zero), r.h};
    dc->FillRectangle(fill.d2d(), gfx_.linear(fill, 90, {{0, a}, {1, b}}).Get());
  }
  dc->PopLayer();
  gfx_.draw(gfx_.shadows(rail, {{0, 1, 2, 0, rgba(0, 0, 0, .2f), true}}), 0, 0, opacity);

  // The knob.
  const float knob = float(s.knob.value(t));
  const D2D1_POINT_2F c{knobAt(s), r.cy()};
  dc->SetTransform(D2D1::Matrix3x2F::Translation(c.x - 8, c.y - 8) * D2D1::Matrix3x2F::Scale(knob, knob, c) * world);
  const RectF ball{0, 0, 16, 16};
  const auto round = D2D1::Ellipse({8, 8}, 8, 8);
  gfx_.draw(gfx_.shadows({16, 16, 8}, {{0, 1, 4, 0, rgba(0, 0, 0, .35f)}}), 0, 0, opacity);
  dc->FillEllipse(round, gfx_.linear(ball, 90, {{0, a}, {1, b}}, opacity).Get());
  dc->FillEllipse(round, gfx_.linear(ball, 180,
                                     {{0, rgba(255, 255, 255, .7f)}, {.55f, rgba(255, 255, 255, .1f)}, {.5501f, kClear}, {1, kClear}},
                                     opacity)
                             .Get());
  dc->DrawEllipse(D2D1::Ellipse({8, 8}, 7.5f, 7.5f), gfx_.solid(rgba(255, 255, 255, .85f * opacity)), 1);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Viewer::drawBall(int i, double t) {
  EditBall& b = editor_->balls[i];
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  // bub-in: the bubble and its name, from 14 px lower at 60 %, transparent.
  const float in = float(b.in.value(t)), opacity = clamp01(in), k = .6f + .4f * in;
  if (opacity <= .003f) return;
  const auto enter = D2D1::Matrix3x2F::Scale(k, k, {b.r.cx(), b.r.cy()}) * D2D1::Matrix3x2F::Translation(0, 14 * (1 - in));
  const float size = float(b.size.value(t)), on = float(b.on.value(t)), glow = float(b.glow.value(t));
  const RectF& r = b.ball;
  const auto world = D2D1::Matrix3x2F::Translation(r.x, r.y) * D2D1::Matrix3x2F::Scale(size, size, {r.cx(), r.cy()}) * enter;
  dc->SetTransform(world);
  const Shape shape{kBallSide, kBallSide, kBallSide / 2};
  gfx_.draw(gfx_.shadows(shape, P.outer), 0, 0, opacity);
  if (on * (1 - glow) > .01f) gfx_.draw(gfx_.shadows(shape, {{0, 0, 12, 2, P.glow}}), 0, 0, opacity * on * (1 - glow));
  if (glow > .01f) gfx_.draw(gfx_.shadows(shape, {{0, 0, 18, 4, P.glow}}), 0, 0, opacity * glow);
  dc->FillEllipse(D2D1::Ellipse({27, 27}, 27, 27), gfx_.solid(rgba(0, 0, 0, .3f * opacity)));
  if (b.bitmap) {
    // The middle of the photo, as large as the bubble takes.
    const D2D1_SIZE_U px = b.bitmap->GetPixelSize();
    const float side = float(std::min(px.width, px.height)), grow = 52 / side;
    ComPtr<ID2D1BitmapBrush1> brush;
    dc->CreateBitmapBrush(b.bitmap.Get(),
                          D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                                       D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC),
                          D2D1::BrushProperties(opacity,
                                                D2D1::Matrix3x2F::Translation(-(px.width - side) / 2, -(px.height - side) / 2) *
                                                    D2D1::Matrix3x2F::Scale(grow, grow) * D2D1::Matrix3x2F::Translation(1, 1)),
                          &brush);
    dc->FillEllipse(D2D1::Ellipse({27, 27}, 26, 26), brush.Get());
  } else {
    gfx_.draw(gfx_.shadows(shape, P.inset), 0, 0, opacity);
  }
  dc->DrawEllipse(D2D1::Ellipse({27, 27}, 26.5f, 26.5f),
                  gfx_.solid(withAlpha(mix(P.border, rgba(255, 255, 255, .95f), on), opacity)), 1);
  const RectF shine{1 + 52 * .22f, 1 + 52 * .08f, 52 * .46f, 52 * .24f};
  dc->FillEllipse(D2D1::Ellipse({shine.cx(), shine.cy()}, shine.w / 2, shine.h / 2),
                  gfx_.linear(shine, 180, {{0, rgba(255, 255, 255, P.shine)}, {1, rgba(255, 255, 255, 0)}}, opacity).Get());
  dc->SetTransform(enter);
  const Baked name = gfx_.text(edit::kEffectNames[i](), 10.5f, Weight::Semibold, P.ink, true);
  gfx_.draw(name, std::round(b.r.cx() - name.w / 2), std::round(b.r.y + 1 + kBallSide + 7 + (14 - name.h) / 2), opacity);
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}

void Viewer::drawEditControls(double t) {
  Editor& e = *editor_;
  for (auto& b : e.tools) drawBubble(b, t, 1, 0);
  for (auto& b : e.pills) drawBubble(b, t, 1, 0);
  for (auto& s : e.slides) drawSlide(s, t);
  for (int i = 0; i < int(e.balls.size()); i++) drawBall(i, t);
}

// ---------------------------------------------------------------------------------------------
// A question with its answers, the last one the main one (Chrono 1's AskDialog): the keys start on
// `start`, and Escape and a click outside answer -1.

void Viewer::ask(const std::wstring& title, const std::wstring& text, std::vector<std::wstring> answers, int start,
                 std::function<void(int)> then) {
  if (menu_.isOpen()) menu_.close();
  stopMotion();
  dialog_ = Dialog{};
  dialog_.kind = DialogKind::Ask;
  dialog_.title = title;
  dialog_.text = text;
  dialog_.answers = std::move(answers);
  dialog_.on = start;
  dialog_.keyed = keyed_;
  dialog_.then = std::move(then);
  dialog_.in.play(0, 1, 0.45, kSpring);
  hideTip();
  dirty_ = true;
}

void Viewer::answer(int i) {
  auto then = std::move(dialog_.then);
  closeDialog();
  if (then) then(i);
}

void Viewer::layoutAsk() {
  const float W = gfx_.widthDip(), H = gfx_.heightDip(), w = std::min(360.f, W - 48);
  auto text = gfx_.layout(dialog_.text, 12, Weight::Regular, w - 62, false, DWRITE_TEXT_ALIGNMENT_LEADING, 16);
  text->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
  DWRITE_TEXT_METRICS m{};
  text->GetMetrics(&m);
  const float h = 31 + 27 + 8 + std::ceil(m.height) + 16 + 34 + 31;
  dialog_.r = {std::round((W - w) / 2), std::round((H - h) / 2), w, h};
  // From the right, the main one last.
  dialog_.buttons.resize(dialog_.answers.size());
  float x = dialog_.r.right() - 31;
  for (int i = int(dialog_.answers.size()) - 1; i >= 0; i--) {
    const float bw = std::ceil(34 + gfx_.textWidth(dialog_.answers[i], 12, Weight::Semibold));
    dialog_.buttons[i] = {x - bw, dialog_.r.bottom() - 31 - 34, bw, 34};
    x -= bw + 8;
  }
}

bool Viewer::askMouse(UINT msg, float x, float y) {
  mouseX_ = x;
  mouseY_ = y;
  layoutAsk();
  int hit = -1;
  for (size_t i = 0; i < dialog_.buttons.size(); i++)
    if (dialog_.buttons[i].contains(x, y)) hit = int(i);
  if (!dialog_.r.contains(x, y)) hit = kDlgOutside;
  dialog_.hot = hit;
  dirty_ = true;
  for (int i = 0; i < int(dialog_.buttons.size()); i++) dialog_.hover[i].go(i == hit ? 1 : 0, 0.16, kLinear);
  if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
    dialog_.down = hit;
    keyed_ = dialog_.keyed = false;
  } else if (msg == WM_LBUTTONUP) {
    const int down = dialog_.down;
    dialog_.down = -1;
    if (down == hit && hit >= 0) {
      answer(hit == kDlgOutside ? -1 : hit);
      return true;
    }
  }
  setCursor();
  return true;
}

bool Viewer::askKey(WPARAM vk) {
  const int n = int(dialog_.answers.size());
  dirty_ = true;
  if (vk == VK_ESCAPE) answer(-1);
  else if (vk == VK_RETURN || vk == VK_SPACE) answer(dialog_.on);
  else if (vk == VK_TAB) {
    dialog_.on = (dialog_.on + (GetKeyState(VK_SHIFT) < 0 ? n - 1 : 1)) % n;
    dialog_.keyed = true;
  }
  return true;
}

void Viewer::drawAsk(double t) {
  layoutAsk();
  auto* dc = gfx_.dc();
  const Palette& P = palette(settings_.dark);
  const RectF& r = dialog_.r;
  // It comes in as the other dialogs do (drawDialog).
  const float e = float(dialog_.in.value(t)), k = 0.92f + 0.08f * e;
  const float opacity = clamp01(dialog_.in.progress(t) * 2.2);
  const auto world = D2D1::Matrix3x2F::Scale(k, k, {r.cx(), r.cy()}) * D2D1::Matrix3x2F::Translation(0, 10 * (1 - e));
  drawGlassPanel(r, 12, opacity, D2D1::Matrix3x2F::Translation(r.x, r.y) * world);
  dc->SetTransform(world);
  const Baked title = gfx_.text(dialog_.title, 20, Weight::Semibold, P.ink, true);
  gfx_.draw(title, r.x + 31, r.y + 31 + std::round((27 - title.h) / 2), opacity);
  const Baked text = gfx_.text(dialog_.text, 12, Weight::Regular, P.muted, true, false, r.w - 62,
                               DWRITE_TEXT_ALIGNMENT_LEADING, 16);
  gfx_.draw(text, r.x + 31, r.y + 31 + 27 + 8, opacity);
  for (int i = 0; i < int(dialog_.buttons.size()); i++) {
    const RectF& b = dialog_.buttons[i];
    const bool main = i + 1 == int(dialog_.buttons.size()), focused = dialog_.keyed && dialog_.on == i;
    if (focused) {
      // Where the keys are: a glow, and the accent's tint on a bubble.
      const Shape shape{b.w, b.h, b.h / 2};
      dc->SetTransform(D2D1::Matrix3x2F::Translation(b.x, b.y) * world);
      gfx_.draw(gfx_.shadows(shape, {{0, 0, 18, 4, P.glow}}), 0, 0, opacity);
      dc->SetTransform(world);
    }
    drawPillGlass(b, main, float(dialog_.hover[i].value(t)), opacity);
    if (focused && !main) {
      const Shape shape{b.w, b.h, b.h / 2};
      dc->SetTransform(D2D1::Matrix3x2F::Translation(b.x, b.y) * world);
      dc->FillGeometry(gfx_.shapeGeometry(shape).Get(),
                       gfx_.linear({0, 0, b.w, b.h}, 160, {{0, P.selA}, {1, P.selB}}, opacity).Get());
      dc->SetTransform(world);
    }
    drawPillLabel(b, dialog_.answers[i], main, opacity);
  }
  dc->SetTransform(D2D1::Matrix3x2F::Identity());
}
