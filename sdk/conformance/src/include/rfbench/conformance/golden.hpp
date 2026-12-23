#ifndef RFBENCH_CONFORMANCE_GOLDEN_HPP
#define RFBENCH_CONFORMANCE_GOLDEN_HPP

// The golden files that keep the web UI and the core together: the C++ tests write them, the web UI's coverage test
// reads them.

#include <string>

#include <nlohmann/json.hpp>

namespace rfbench::conformance {

/**
 * Fails when a golden file differs from what the code produces; with RFBENCH_UPDATE_GOLDEN=1 it writes the file instead.
 * Numbers are compared and written with twelve digits, so that no compiler's last bit counts.
 *
 * @param file the file's name in webui/src/lib/fixtures
 * @param actual what the code produces
 */
void expect_golden(std::string const &file, nlohmann::json actual);

} // namespace rfbench::conformance

#endif
