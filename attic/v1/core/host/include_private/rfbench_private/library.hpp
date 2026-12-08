#ifndef RFBENCH_PRIVATE_LIBRARY_HPP
#define RFBENCH_PRIVATE_LIBRARY_HPP

#include <expected>
#include <filesystem>
#include <string>

// The platform-specific code (core/host/library.cpp): opening a shared library.

namespace rfbench {

using LibraryHandle = void *;

/**
 * Converts a path to UTF-8 text for messages, whatever the platform's path encoding.
 *
 * @param path the path
 *
 * @return the path in UTF-8
 */
[[nodiscard]] std::string to_utf8(std::filesystem::path const &path);

/**
 * Opens a shared library. The handle is never closed: registered plugins keep code of the library.
 *
 * @param path the library file
 *
 * @return the handle, or the loader's error message
 */
[[nodiscard]] std::expected<LibraryHandle, std::string> open_library(std::filesystem::path const &path);

/**
 * Looks up an exported function.
 *
 * @param handle a handle from open_library
 * @param name the symbol name
 *
 * @return the address, or nullptr when the library does not export it
 */
[[nodiscard]] void *find_symbol(LibraryHandle handle, char const *name);

} // namespace rfbench

#endif
