#ifndef RFBENCH_PRIVATE_EXECUTABLE_PATH_HPP
#define RFBENCH_PRIVATE_EXECUTABLE_PATH_HPP

#include <expected>
#include <filesystem>
#include <string>

// The platform-specific code (core/executable_path.cpp): finding the running executable.

namespace rfbench {

/**
 * Finds the file of the running executable.
 *
 * @return its path, or why it is unknown
 */
[[nodiscard]] std::expected<std::filesystem::path, std::string> executable_path();

} // namespace rfbench

#endif
