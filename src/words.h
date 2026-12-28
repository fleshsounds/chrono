// What Chrono says, in the language picked in Ajustes: English unless it is Spanish. Each text of
// words.inc is a function (say::cancel()), so none keeps the language it was first read in.
#pragma once

#include <atomic>
#include <string>

enum class Language { English, Spanish };

namespace say {

// (The threads that read and write files say what went wrong too.)
inline std::atomic<Language> language{Language::English};

using Text = const wchar_t* (*)();

#define WORD(name, english, spanish) \
  inline const wchar_t* name() { return language == Language::Spanish ? spanish : english; }
#include "words.inc"
#undef WORD

// A text with its value in place of `{}`.
inline std::wstring with(Text text, const std::wstring& value) {
  std::wstring whole = text();
  return whole.replace(whole.find(L"{}"), 2, value);
}

}  // namespace say
