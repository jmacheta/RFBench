#ifndef RFBENCH_INSTALLATION_HPP
#define RFBENCH_INSTALLATION_HPP

#include <expected>
#include <filesystem>
#include <string>

// The installation's data, found relative to the running executable; the build tree has the same layout.

namespace rfbench {

/**
 * Finds the directory of the web GUI's files.
 *
 * @return <datadir>/rfbench/gui of the installation, or why the executable's path is unknown
 */
[[nodiscard]] std::expected<std::filesystem::path, std::string> gui_directory();

} // namespace rfbench

#endif
