#include "rfbench_private/library.hpp"

#include <array>
#include <exception>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rfbench {

std::string to_utf8(std::filesystem::path const &path) {
  try {
    std::u8string const text = path.u8string();
    return {text.begin(), text.end()};
  } catch(std::exception const &) { // a Windows path with an unpaired surrogate has no UTF-8 form
    return "(a path that is not valid Unicode)";
  }
}

#ifdef _WIN32

namespace {

/**
 * Describes a Windows error code in UTF-8, whatever the system's code page.
 *
 * @param code the error code from GetLastError
 *
 * @return the system's message, or the code when the system has none
 */
[[nodiscard]] std::string error_text(DWORD code) {
  std::array<wchar_t, 512> wide{};
  DWORD const length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, wide.data(),
                                      static_cast<DWORD>(wide.size()), nullptr);
  if(length == 0) {
    return "error " + std::to_string(code);
  }
  std::wstring text{wide.data(), length};
  while(!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
    text.pop_back();
  }
  return to_utf8(std::filesystem::path{text});
}

} // namespace

std::expected<LibraryHandle, std::string> open_library(std::filesystem::path const &path) {
  // the plugin's own dependencies are found next to it, then in the program's folder and the system folders, never in the current folder
  std::error_code error;
  std::filesystem::path const absolute = std::filesystem::absolute(path, error);
  if(error) {
    return std::unexpected(to_utf8(path) + ": " + error.message());
  }
  HMODULE const handle = LoadLibraryExW(absolute.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if(handle == nullptr) {
    return std::unexpected(to_utf8(path) + ": " + error_text(GetLastError()));
  }
  return reinterpret_cast<LibraryHandle>(handle);
}

void *find_symbol(LibraryHandle handle, char const *name) {
  return reinterpret_cast<void *>(GetProcAddress(reinterpret_cast<HMODULE>(handle), name));
}

#else

std::expected<LibraryHandle, std::string> open_library(std::filesystem::path const &path) {
  LibraryHandle handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if(handle == nullptr) {
    return std::unexpected(dlerror()); // NOLINT(concurrency-mt-unsafe): glibc and musl keep the message per thread
  }
  return handle;
}

void *find_symbol(LibraryHandle handle, char const *name) { return dlsym(handle, name); }

#endif

} // namespace rfbench
