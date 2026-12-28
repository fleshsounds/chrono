// library.json on the disk (store.h): read whole, written aside and then put in place, and set aside
// when it is damaged. A file that is there but cannot be read is never taken for one that is missing.
#pragma once

#include "common.h"

namespace library_file {

// Missing: there is none. Held: there is one, and it cannot be read now (another program has it, or its
// disk fails).
enum class Found { Whole, Missing, Held };
Found read(const std::wstring& path, std::string& text);

// The error Windows gives, or ERROR_SUCCESS. The file from before stays until the new one is whole.
DWORD write(const std::wstring& path, const std::string& text);

// A damaged file keeps its content beside itself under the first free name: library.json.backup, then
// library.json.2.backup and so on. The new path, or empty when it could be neither moved nor copied.
std::wstring setAside(const std::wstring& path);

}  // namespace library_file
