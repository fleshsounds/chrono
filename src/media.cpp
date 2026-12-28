#include "media.h"

#include "anim.h"

#include <systemmediatransportcontrolsinterop.h>
#include <windows.media.h>
#include <wrl/event.h>
#include <wrl/wrappers/corewrappers.h>

#pragma comment(lib, "runtimeobject.lib")

using namespace ABI::Windows::Media;
using ABI::Windows::Foundation::ITypedEventHandler;
using Microsoft::WRL::Callback;
using Microsoft::WRL::Wrappers::HStringReference;

MediaKey mediaKeyOf(LPARAM lp) {
  switch (GET_APPCOMMAND_LPARAM(lp)) {
    case APPCOMMAND_MEDIA_PLAY_PAUSE: return MediaKey::Toggle;
    case APPCOMMAND_MEDIA_PLAY: return MediaKey::Play;
    case APPCOMMAND_MEDIA_PAUSE: return MediaKey::Pause;
    case APPCOMMAND_MEDIA_STOP: return MediaKey::Stop;
    case APPCOMMAND_MEDIA_NEXTTRACK: return MediaKey::Next;
    case APPCOMMAND_MEDIA_PREVIOUSTRACK: return MediaKey::Previous;
    case APPCOMMAND_MEDIA_FAST_FORWARD: return MediaKey::Forward;
    case APPCOMMAND_MEDIA_REWIND: return MediaKey::Back;
    default: return MediaKey::None;
  }
}

namespace {

// Windows counts time in ticks of 100 ns.
constexpr double kTicksPerSecond = 1e7;
constexpr INT64 kTicksPerMillisecond = 10000;
// Windows carries the time on by itself: it is told again when it is this many seconds off, and
// every so often all the same.
constexpr double kDrift = 1, kRetell = 5;

MediaKey keyOf(SystemMediaTransportControlsButton button) {
  switch (button) {
    case SystemMediaTransportControlsButton_Play: return MediaKey::Play;
    case SystemMediaTransportControlsButton_Pause: return MediaKey::Pause;
    case SystemMediaTransportControlsButton_Stop: return MediaKey::Stop;
    case SystemMediaTransportControlsButton_Next: return MediaKey::Next;
    case SystemMediaTransportControlsButton_Previous: return MediaKey::Previous;
    case SystemMediaTransportControlsButton_FastForward: return MediaKey::Forward;
    case SystemMediaTransportControlsButton_Rewind: return MediaKey::Back;
    default: return MediaKey::None;
  }
}

ABI::Windows::Foundation::TimeSpan span(double seconds) {
  return ABI::Windows::Foundation::TimeSpan{INT64(seconds * kTicksPerSecond)};
}

}  // namespace

struct MediaControls::Impl {
  ComPtr<ISystemMediaTransportControls> controls;
  ComPtr<ISystemMediaTransportControls2> timeline;
  EventRegistrationToken pressed{}, moved{};
  bool tried = false, on = false;
  State last;
  double told = 0;  // when the time was last told

  void start(HWND hwnd) {
    tried = true;
    ComPtr<ISystemMediaTransportControlsInterop> interop;
    HRESULT hr = RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Media_SystemMediaTransportControls).Get(),
                                        IID_PPV_ARGS(&interop));
    if (SUCCEEDED(hr)) hr = interop->GetForWindow(hwnd, IID_PPV_ARGS(&controls));
    if (FAILED(hr)) {
      logLine("media controls: %08lx", hr);
      controls.Reset();
      return;
    }
    // Both handlers run on threads of Windows' own: the window gets a message.
    using Pressed = ITypedEventHandler<SystemMediaTransportControls*, SystemMediaTransportControlsButtonPressedEventArgs*>;
    controls->add_ButtonPressed(
        Callback<Pressed>([hwnd](ISystemMediaTransportControls*, ISystemMediaTransportControlsButtonPressedEventArgs* args) {
          SystemMediaTransportControlsButton button;
          if (FAILED(args->get_Button(&button))) return S_OK;
          PostMessageW(hwnd, WM_APP_MEDIA, WPARAM(keyOf(button)), 0);
          return S_OK;
        }).Get(),
        &pressed);
    if (FAILED(controls.As(&timeline))) return;
    using Moved = ITypedEventHandler<SystemMediaTransportControls*, PlaybackPositionChangeRequestedEventArgs*>;
    timeline->add_PlaybackPositionChangeRequested(
        Callback<Moved>([hwnd](ISystemMediaTransportControls*, IPlaybackPositionChangeRequestedEventArgs* args) {
          ABI::Windows::Foundation::TimeSpan to{};
          if (SUCCEEDED(args->get_RequestedPlaybackPosition(&to)))
            PostMessageW(hwnd, WM_APP_MEDIA, WPARAM(MediaKey::Seek), LPARAM(to.Duration / kTicksPerMillisecond));
          return S_OK;
        }).Get(),
        &moved);
  }

  void enable() {
    on = true;
    controls->put_IsEnabled(TRUE);
    controls->put_IsPlayEnabled(TRUE);
    controls->put_IsPauseEnabled(TRUE);
    controls->put_IsStopEnabled(TRUE);
    controls->put_IsFastForwardEnabled(TRUE);
    controls->put_IsRewindEnabled(TRUE);
  }

  void showTitle(const std::wstring& title) {
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> shown;
    ComPtr<IVideoDisplayProperties> video;
    if (SUCCEEDED(controls->get_DisplayUpdater(&shown)) && SUCCEEDED(shown->put_Type(MediaPlaybackType_Video)) &&
        SUCCEEDED(shown->get_VideoProperties(&video))) {
      video->put_Title(HStringReference(title.c_str(), unsigned(title.size())).Get());
      video->put_Subtitle(HStringReference(L"Chrono").Get());
      shown->Update();
    }
  }

  void tellTimeline(const State& s) {
    timeline->put_PlaybackRate(s.rate);
    ComPtr<IInspectable> made;
    ComPtr<ISystemMediaTransportControlsTimelineProperties> line;
    if (FAILED(RoActivateInstance(
            HStringReference(RuntimeClass_Windows_Media_SystemMediaTransportControlsTimelineProperties).Get(), &made)) ||
        FAILED(made.As(&line)))
      return;
    line->put_StartTime(span(0));
    line->put_MinSeekTime(span(0));
    line->put_EndTime(span(s.duration));
    line->put_MaxSeekTime(span(s.duration));
    line->put_Position(span(std::min(s.duration, std::max(0.0, s.time))));
    timeline->UpdateTimelineProperties(line.Get());
  }
};

MediaControls::MediaControls() : impl_(std::make_unique<Impl>()) {}

MediaControls::~MediaControls() {
  Impl& m = *impl_;
  clear();
  if (m.timeline) m.timeline->remove_PlaybackPositionChangeRequested(m.moved);
  if (m.controls) m.controls->remove_ButtonPressed(m.pressed);
}

void MediaControls::update(HWND hwnd, const State& s) {
  Impl& m = *impl_;
  if (!m.tried) m.start(hwnd);
  if (!m.controls) return;
  const bool fresh = !m.on;
  if (fresh) m.enable();
  if (fresh || s.neighbors != m.last.neighbors) {
    m.controls->put_IsNextEnabled(s.neighbors);
    m.controls->put_IsPreviousEnabled(s.neighbors);
    m.last.neighbors = s.neighbors;
  }
  if (fresh || s.title != m.last.title) m.showTitle(s.title);
  if (fresh || s.playing != m.last.playing)
    m.controls->put_PlaybackStatus(s.playing ? MediaPlaybackStatus_Playing : MediaPlaybackStatus_Paused);
  const double t = now(), expected = m.last.time + (m.last.playing ? (t - m.told) * m.last.rate : 0);
  const bool tell = fresh || s.title != m.last.title || s.playing != m.last.playing || s.rate != m.last.rate ||
                    s.duration != m.last.duration || std::fabs(s.time - expected) > kDrift || t - m.told > kRetell;
  if (!tell) return;
  m.last = s;
  m.told = t;
  if (!m.timeline || s.duration <= 0) return;
  m.tellTimeline(s);
}

void MediaControls::clear() {
  Impl& m = *impl_;
  if (!m.controls || !m.on) return;
  m.on = false;
  ComPtr<ISystemMediaTransportControlsDisplayUpdater> shown;
  if (SUCCEEDED(m.controls->get_DisplayUpdater(&shown))) {
    shown->ClearAll();
    shown->Update();
  }
  m.controls->put_PlaybackStatus(MediaPlaybackStatus_Closed);
  m.controls->put_IsEnabled(FALSE);
}
