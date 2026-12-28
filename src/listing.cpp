#include "listing.h"

#include "anim.h"

#include <mutex>
#include <thread>

namespace {

constexpr double kSilence = 2;  // seconds

// Whether the drive or the share is there at all: with it gone, each file on it would take as long
// to say so.
bool reachable(const std::wstring& drive) {
  if (drive.empty()) return true;
  WIN32_FILE_ATTRIBUTE_DATA info;
  return GetFileAttributesExW(drive.c_str(), GetFileExInfoStandard, &info) || GetLastError() == ERROR_ACCESS_DENIED;
}

void send(HWND hwnd, std::unique_ptr<Listed> part) {
  if (PostMessageW(hwnd, WM_APP_LISTED, 0, reinterpret_cast<LPARAM>(part.get()))) part.release();
}

}  // namespace

struct Lister::Drives {
  struct Drive {
    bool busy = false;      // a thread works on it
    bool answered = false;  // since that thread took what it works on
    double since = 0;       // when it took it
    std::optional<Question> next;
  };
  std::mutex mutex;
  std::map<std::wstring, Drive> all;
};

Lister::Lister() : drives_(std::make_shared<Drives>()) {}

void Lister::ask(HWND hwnd, const Question& question) {
  std::map<std::wstring, Question> parts;
  for (auto& p : question.shown) parts[driveOf(p)].shown.push_back(p);
  if (!question.folder.empty()) parts[driveOf(question.folder)].folder = question.folder;
  for (auto& p : question.files) parts[driveOf(p)].files.push_back(p);
  for (auto& f : question.folders) parts[driveOf(f)].folders.push_back(f);
  // (An empty library gets its answer too.)
  if (parts.empty()) send(hwnd, std::make_unique<Listed>());

  std::lock_guard lock(drives_->mutex);
  for (auto& [name, part] : parts) {
    Drives::Drive& drive = drives_->all[name];
    drive.next = std::move(part);
    if (drive.busy) continue;
    drive.busy = true;
    drive.answered = false;
    drive.since = now();
    std::thread(run, drives_, name, hwnd).detach();
  }
}

bool Lister::silent(const std::wstring& path) const {
  std::lock_guard lock(drives_->mutex);
  const auto it = drives_->all.find(driveOf(path));
  return it != drives_->all.end() && it->second.busy && !it->second.answered && now() - it->second.since >= kSilence;
}

void Lister::run(std::shared_ptr<Drives> drives, std::wstring name, HWND hwnd) {
  Drives::Drive& drive = [&]() -> Drives::Drive& {
    std::lock_guard lock(drives->mutex);
    return drives->all[name];  // (a map's elements stay where they are)
  }();
  const auto replaced = [&] {
    std::lock_guard lock(drives->mutex);
    return drive.next.has_value();
  };
  for (;;) {
    Question asked;
    {
      std::lock_guard lock(drives->mutex);
      if (!drive.next) {
        drive.busy = false;
        return;
      }
      asked = std::move(*drive.next);
      drive.next.reset();
      drive.answered = false;
      drive.since = now();
    }
    const bool there = reachable(name);
    {
      std::lock_guard lock(drives->mutex);
      drive.answered = true;
    }

    const auto lookUp = [&](const std::vector<std::wstring>& paths) {
      if (paths.empty()) return;
      auto part = std::make_unique<Listed>();
      for (auto& path : paths) {
        if (replaced()) return;
        Entry e;
        const bool found = there && statFile(path, e);
        part->files.emplace_back(path, found ? std::optional<Entry>(std::move(e)) : std::nullopt);
      }
      send(hwnd, std::move(part));
    };
    const auto list = [&](const std::wstring& folder, bool onShow) {
      if (replaced()) return;
      auto part = std::make_unique<Listed>();
      part->folder = folder;
      bool ok = false;
      std::vector<Entry> files;
      if (there) files = listFolder(folder, ok, replaced);
      if (replaced()) return;  // (it may have been left half way)
      if (ok) part->count = int(files.size());
      if (onShow) part->listing = std::move(files);
      send(hwnd, std::move(part));
    };
    lookUp(asked.shown);
    if (!asked.folder.empty()) list(asked.folder, true);
    lookUp(asked.files);
    for (auto& folder : asked.folders) list(folder, false);
  }
}
