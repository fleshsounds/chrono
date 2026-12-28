#include "reel.h"

#include "animation.h"
#include "photo_card.h"

namespace {

std::atomic<int> gThreads{0};

// Frames made ahead of the one on show: this many, or fewer when they are so large that they would take
// more than this, and one at least.
constexpr size_t kFramesAhead = 4;
constexpr uint64_t kBytesAhead = 128ull << 20;

// How long waitAll gives the threads to end: this many naps of this many milliseconds.
constexpr int kEndNaps = 200;
constexpr DWORD kEndNap = 10;

}  // namespace

struct Reel::State {
  HWND hwnd = nullptr;
  std::wstring path;
  std::shared_ptr<PhotoCard> card;
  std::atomic<bool> stop{false}, inMemory{false};
  std::mutex m;
  std::condition_variable wake;
  std::deque<std::unique_ptr<Decoded>> ready;

  // Lap after lap, the first one without the frame the viewer already shows.
  void play() {
    const auto moving = Animation::openWhole(path);
    if (!moving) return;
    const uint64_t frame = uint64_t(moving->width()) * moving->height() * 4;
    const size_t ahead = size_t(std::clamp<uint64_t>(kBytesAhead / frame, 1, kFramesAhead));
    for (int lap = 0; !moving->laps() || lap < moving->laps(); lap++) {
      size_t read = 0;
      for (; !stop && moving->next(); read++)
        if ((lap || read) && !hand(*moving, ahead)) return;
      if (stop || read < 2) return;
      moving->rewind();
    }
  }

  // One more frame for the window, once it has room for it; false to stop.
  bool hand(const Animation& moving, size_t ahead) {
    bool awaited;
    {
      std::unique_lock lock(m);
      wake.wait(lock, [&] { return stop || ready.size() < ahead; });
      awaited = ready.empty();
    }
    if (stop) return false;
    auto d = std::make_unique<Decoded>();
    d->path = path;
    d->width = moving.width();
    d->height = moving.height();
    d->frames.push_back(moving.canvas());
    d->delays.push_back(moving.delay());
    d->streamed = d->ok = true;
    // (With one waiting already, it gives way to the window and to the photos being opened.)
    if (!inMemory) card->take(*d, [awaited] { return !awaited; }, [this] { return stop.load(); });
    if (stop) return false;
    {
      std::lock_guard lock(m);
      ready.push_back(std::move(d));
    }
    PostMessageW(hwnd, WM_APP_REEL, 0, 0);
    return true;
  }
};

Reel::Reel(HWND hwnd, const std::wstring& path, std::shared_ptr<PhotoCard> card) : state_(std::make_shared<State>()) {
  state_->hwnd = hwnd;
  state_->path = path;
  state_->card = std::move(card);
  gThreads++;
  std::thread([state = state_] {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try {
      state->play();
    } catch (const std::bad_alloc&) {
      logLine("reel: no memory for %ls", state->path.c_str());
    }
    releaseWic();
    CoUninitialize();
    gThreads--;
  }).detach();
}

Reel::~Reel() {
  state_->stop = true;
  {
    std::lock_guard lock(state_->m);  // (so the thread is not between its check and its wait)
  }
  state_->wake.notify_all();
}

std::unique_ptr<Decoded> Reel::next() {
  std::unique_ptr<Decoded> frame;
  {
    std::lock_guard lock(state_->m);
    if (state_->ready.empty()) return nullptr;
    frame = std::move(state_->ready.front());
    state_->ready.pop_front();
  }
  state_->wake.notify_all();
  return frame;
}

void Reel::inMemory() { state_->inMemory = true; }

void Reel::waitAll() {
  for (int i = 0; i < kEndNaps && gThreads > 0; i++) Sleep(kEndNap);
}
