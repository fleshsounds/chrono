// Test tool: runs a program as if this were a very weak PC, and ends with its exit code.
// Usage: weak.exe <program> [arguments...]
//
// The PC it stands for has a Celeron N2840 (2014: two slow cores) and 4 GB of memory:
// - Two processors, on two different cores of this PC.
// - Each a fifth as fast as here (kShare). PassMark gives the N2840 667 points in one thread and
//   820 in floating point for both cores; the Core i7-8700 this was tuned on gets 2624 and 27865 for its six:
//   a quarter in one thread, a tenth in the arithmetic that drawing without a graphics card is made of.
// - No more than 1.5 GB of memory, what Windows leaves free of 4 GB.
// It goes ahead of the rest of this PC's work, so what else is running weighs little on the times. Two may
// run at once, on processors of their own: CHRONO2_WEAK_LANE=1 is the second pair (measure.py gives it).
//
// The processors are slowed down by stopping the program for four milliseconds of every five. Windows' own
// limit (JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP) counts over half a second: the program went at full speed for a
// tenth of it and stood still for the rest, which is nothing like a slow PC.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace {

constexpr double kShare = 0.2;           // of the time the program runs
constexpr double kPauseMs = 4;           // each stop, about
constexpr SIZE_T kMemory = 1536u << 20;  // bytes the program may have
constexpr int kProcessors = 2;
constexpr int kLanes = 2;                // how many may run at once
constexpr UINT kCannotRun = 126;         // exit code when the program did not start

using ChangeProcess = LONG(NTAPI*)(HANDLE);

double nowMs() {
  static const LONGLONG frequency = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return double(t.QuadPart) * 1000 / double(frequency);
}

// The first thread of each of `wanted` cores, after leaving `skipped` aside; nothing where there are not so many.
DWORD_PTR threadsOfCores(int skipped, int wanted) {
  DWORD_PTR chosen = 0;
  int count = 0;
  SYSTEM_LOGICAL_PROCESSOR_INFORMATION list[256];
  DWORD size = sizeof list;
  if (GetLogicalProcessorInformation(list, &size))
    for (DWORD i = 0; i < size / sizeof list[0] && count < wanted; i++) {
      if (list[i].Relationship != RelationProcessorCore) continue;
      if (skipped-- > 0) continue;
      chosen |= list[i].ProcessorMask & (~list[i].ProcessorMask + 1);
      count++;
    }
  return count == wanted ? chosen : 0;
}

// Those of its lane; on a PC with fewer cores, those of the first two, or two threads of the only one there is.
DWORD_PTR twoProcessors() {
  wchar_t lane[8] = L"";
  GetEnvironmentVariableW(L"CHRONO2_WEAK_LANE", lane, 8);
  if (const DWORD_PTR own = threadsOfCores(_wtoi(lane) * kProcessors, kProcessors)) return own;
  const DWORD_PTR first = threadsOfCores(0, kProcessors);
  return first ? first : 3;
}

HANDLE makeJob() {
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_AFFINITY | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  limits.BasicLimitInformation.Affinity = twoProcessors();
  limits.ProcessMemoryLimit = kMemory;
  if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) return nullptr;
  return job;
}

// The command line after this program's own name, as it was written.
std::wstring programToRun() {
  const wchar_t* line = GetCommandLineW();
  const wchar_t end = *line == L'"' ? L'"' : L' ';
  if (end == L'"') line++;
  while (*line && *line != end) line++;
  if (*line) line++;
  while (*line == L' ') line++;
  return line;
}

// This thread, which counts the time by itself, never takes it from the program, nor from another lane's.
void leaveItsProcessors() {
  DWORD_PTR here = 0, all = 0;
  GetProcessAffinityMask(GetCurrentProcess(), &here, &all);
  const DWORD_PTR others = here & ~twoProcessors(), free = others & ~threadsOfCores(0, kProcessors * kLanes);
  if (others) SetThreadAffinityMask(GetCurrentThread(), free ? free : others);
}

// Runs the process kShare of the time until it ends. Each run lasts what the stop before it calls for, since
// Windows wakes this thread when it can.
void slowDown(HANDLE process) {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto stop = reinterpret_cast<ChangeProcess>(GetProcAddress(ntdll, "NtSuspendProcess"));
  const auto go = reinterpret_cast<ChangeProcess>(GetProcAddress(ntdll, "NtResumeProcess"));
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  leaveItsProcessors();
  const HANDLE either[] = {process, timer};
  LARGE_INTEGER pause;
  pause.QuadPart = LONGLONG(-kPauseMs * 10000);  // from now, in 100 ns
  for (double stopped = nowMs();;) {
    stop(process);
    SetWaitableTimer(timer, &pause, 0, nullptr, nullptr, FALSE);
    if (WaitForMultipleObjects(2, either, FALSE, INFINITE) == WAIT_OBJECT_0) return;
    go(process);
    const double running = nowMs(), until = running + (running - stopped) * kShare / (1 - kShare);
    while (nowMs() < until) YieldProcessor();
    stopped = nowMs();
  }
}

}  // namespace

int wmain() {
  std::wstring line = programToRun();
  const HANDLE job = makeJob();
  STARTUPINFOW start{sizeof start};
  PROCESS_INFORMATION process{};
  if (line.empty() || !job ||
      !CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | HIGH_PRIORITY_CLASS, nullptr, nullptr,
                      &start, &process)) {
    fwprintf(stderr, L"weak: could not run %ls (error %lu)\n", line.c_str(), GetLastError());
    return kCannotRun;
  }
  if (!AssignProcessToJobObject(job, process.hProcess)) {
    fwprintf(stderr, L"weak: could not hold %ls (error %lu)\n", line.c_str(), GetLastError());
    TerminateProcess(process.hProcess, kCannotRun);
    return kCannotRun;
  }
  ResumeThread(process.hThread);
  slowDown(process.hProcess);
  DWORD code = 0;
  GetExitCodeProcess(process.hProcess, &code);
  return int(code);
}
