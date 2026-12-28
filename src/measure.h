// What a test's run costs: nothing here does anything outside the tests.
#pragma once

#include "anim.h"
#include "gfx.h"

#include <map>
#include <utility>

// CHRONO2_PHASES: how long each part of a window's frame takes, the graphics card's work included (each
// part is waited for, so the frame itself takes longer). The log gets them every 60 frames, or a
// measured run its own.
class FramePhases {
 public:
  using Spent = std::vector<std::pair<const char*, double>>;  // each part and its seconds, in their order

  void start() { mark_ = now(); }
  void end(const char* part, Gfx& gfx);
  void frameDone();
  Spent take();  // what there is so far, for a measured run: from then on nothing goes to the log

 private:
  static constexpr int kFrames = 60;
  const bool on_ = GetEnvironmentVariableW(L"CHRONO2_PHASES", nullptr, 0) != 0;
  Spent spent_;
  int counted_ = 0;
  bool taken_ = false;
  double mark_ = 0;
};
FramePhases& framePhases();

// A measured run, part by part: a line of JSON in a file for each part, with the milliseconds each of
// its frames took and the processors' seconds, Chrono's (and its window's thread's alone) and the rest of
// the PC's (what else ran while it was measured), and a last one for the whole run.
class Measure {
 public:
  using Counts = std::map<std::string, int64_t>;

  explicit Measure(const std::wstring& report);  // the first part, "start", begins
  ~Measure();
  Measure(const Measure&) = delete;
  Measure& operator=(const Measure&) = delete;

  // The part before ends and another begins; `totals` are counts that go on along the run (a video's
  // frames), of which each part takes what they grew.
  void begin(const std::string& part, const Counts& totals);
  void frame(double seconds) { frames_.push_back(seconds * 1000); }
  void count(const char* what, int64_t howMany) { counts_[what] += howMany; }
  void moment(const char* what);  // how long after the process began it came
  void end(const Counts& totals, uint64_t videoMemory);

 private:
  void writePart(const Counts& totals);
  void startClocks();

  FILE* file_ = nullptr;
  std::string part_ = "start";
  double partSince_ = 0, pcBefore_ = 0;
  uint64_t cyclesBefore_ = 0, windowCyclesBefore_ = 0;
  std::vector<double> frames_;
  Counts counts_, totalsBefore_;
  std::vector<std::pair<std::string, double>> moments_;  // in milliseconds
};
