// What of the library is still on disk. Each drive or network share is asked on a thread of its own,
// so one that does not answer (a NAS that is off: Windows takes some twenty seconds to say so)
// holds back only what is on it. What is on show comes first, and each part is sent as soon as it
// is known.
#pragma once

#include "image.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr UINT WM_APP_LISTED = WM_APP + 4;  // lParam: Listed* (the window takes ownership)

// A part of the answer: some files or, when `folder` says which, a folder of the bar.
struct Listed {
  std::vector<std::pair<std::wstring, std::optional<Entry>>> files;  // each as it is now, or gone
  std::wstring folder;
  int count = -1;                             // its photos and videos (-1: it cannot be read)
  std::optional<std::vector<Entry>> listing;  // them, when it is the folder on show
};

class Lister {
 public:
  // What to look up: the files and the folder of the tab on show, then the rest.
  struct Question {
    std::vector<std::wstring> shown;
    std::wstring folder;
    std::vector<std::wstring> files, folders;
  };
  Lister();
  // In place of what was asked before: a drive still busy with that leaves it and goes on with this.
  void ask(HWND hwnd, const Question& question);
  // Whether the drive this is on has gone two seconds without answering at all.
  bool silent(const std::wstring& path) const;

 private:
  struct Drives;
  static void run(std::shared_ptr<Drives> drives, std::wstring drive, HWND hwnd);
  std::shared_ptr<Drives> drives_;  // (also the threads', which may outlive the window)
};
