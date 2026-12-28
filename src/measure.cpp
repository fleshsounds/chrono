#include "measure.h"

#include <intrin.h>
#include <psapi.h>

namespace {

uint64_t processCycles() {
  ULONG64 cycles = 0;
  QueryProcessCycleTime(GetCurrentProcess(), &cycles);
  return cycles;
}

uint64_t threadCycles() {
  ULONG64 cycles = 0;
  QueryThreadCycleTime(GetCurrentThread(), &cycles);
  return cycles;
}

// The processor counts a process's cycles at the pace of its time stamp, which doesn't change.
double cyclesPerSecond() {
  static const double pace = [] {
    const double since = now();
    const uint64_t before = __rdtsc();
    while (now() - since < 0.02) YieldProcessor();
    return double(__rdtsc() - before) / (now() - since);
  }();
  return pace;
}

double secondsOf(const FILETIME& t) { return double(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 1e7; }

double secondsSinceProcessBegan() {
  FILETIME began, ignored, current;
  GetProcessTimes(GetCurrentProcess(), &began, &ignored, &ignored, &ignored);
  GetSystemTimePreciseAsFileTime(&current);
  return secondsOf(current) - secondsOf(began);
}

// The seconds every processor of the PC has worked, for whoever it was.
double pcSeconds() {
  FILETIME idle, kernel, user;
  GetSystemTimes(&idle, &kernel, &user);
  return secondsOf(kernel) + secondsOf(user) - secondsOf(idle);  // (kernel has the idle time in it)
}

}  // namespace

// --- The parts of a frame -----------------------------------------------------------------------------

void FramePhases::end(const char* part, Gfx& gfx) {
  if (!on_) return;
  gfx.dc()->Flush();
  gfx.finish();
  auto at = std::find_if(spent_.begin(), spent_.end(), [&](auto& s) { return !strcmp(s.first, part); });
  if (at == spent_.end()) at = spent_.insert(at, {part, 0.0});
  at->second += now() - mark_;
  mark_ = now();
}

void FramePhases::frameDone() {
  if (!on_ || taken_ || ++counted_ != kFrames) return;
  std::string line;
  for (auto& [part, seconds] : spent_) {
    char text[64];
    sprintf_s(text, "%s%s %.2f", line.empty() ? "" : ", ", part, seconds / kFrames * 1000);
    line += text;
  }
  logLine("phases, ms a frame: %s", line.c_str());
  counted_ = 0;
  spent_.clear();
}

FramePhases::Spent FramePhases::take() {
  taken_ = true;
  return std::exchange(spent_, {});
}

FramePhases& framePhases() {
  static FramePhases phases;
  return phases;
}

// --- A measured run -----------------------------------------------------------------------------------

Measure::Measure(const std::wstring& report) {
  _wfopen_s(&file_, report.c_str(), L"w");
  cyclesPerSecond();
  framePhases().take();
  startClocks();
}

void Measure::startClocks() {
  partSince_ = now();
  cyclesBefore_ = processCycles();
  windowCyclesBefore_ = threadCycles();
  pcBefore_ = pcSeconds();
}

Measure::~Measure() {
  if (file_) fclose(file_);
}

void Measure::begin(const std::string& part, const Counts& totals) {
  writePart(totals);
  part_ = part;
}

void Measure::moment(const char* what) { moments_.emplace_back(what, secondsSinceProcessBegan() * 1000); }

void Measure::writePart(const Counts& totals) {
  const double seconds = now() - partSince_, own = double(processCycles() - cyclesBefore_) / cyclesPerSecond();
  const double window = double(threadCycles() - windowCyclesBefore_) / cyclesPerSecond();
  if (file_) {
    fprintf(file_, "{\"part\": \"%s\", \"seconds\": %.4f, \"cpu\": %.4f, \"windowCpu\": %.4f, \"others\": %.4f, \"frames\": [",
            part_.c_str(), seconds, own, window, std::max(0.0, pcSeconds() - pcBefore_ - own));
    for (size_t i = 0; i < frames_.size(); i++) fprintf(file_, "%s%.2f", i ? ", " : "", frames_[i]);
    fprintf(file_, "], \"counts\": {");
    for (auto& [what, total] : totals) counts_[what] += total - totalsBefore_[what];
    const char* comma = "";
    for (auto& [what, howMany] : counts_) fprintf(file_, "%s\"%s\": %lld", std::exchange(comma, ", "), what.c_str(), howMany);
    fprintf(file_, "}, \"phases\": {");
    comma = "";
    for (auto& [what, spent] : framePhases().take()) fprintf(file_, "%s\"%s\": %.3f", std::exchange(comma, ", "), what, spent * 1000);
    fprintf(file_, "}}\n");
  }
  totalsBefore_ = totals;
  counts_.clear();
  frames_.clear();
  startClocks();
}

void Measure::end(const Counts& totals, uint64_t videoMemory) {
  writePart(totals);
  if (!file_) return;
  PROCESS_MEMORY_COUNTERS memory{sizeof memory};
  K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof memory);
  fprintf(file_, "{\"moments\": {");
  const char* comma = "";
  for (auto& [what, ms] : moments_) fprintf(file_, "%s\"%s\": %.1f", std::exchange(comma, ", "), what.c_str(), ms);
  fprintf(file_, "}, \"privateBytes\": %llu, \"workingSet\": %llu, \"videoMemory\": %llu}\n", uint64_t(memory.PeakPagefileUsage),
          uint64_t(memory.PeakWorkingSetSize), videoMemory);
  fclose(std::exchange(file_, nullptr));
}
