#ifndef RFBENCH_VERSION_HPP
#define RFBENCH_VERSION_HPP

#include <string_view>

namespace rfbench {

/**
 * Reports the core's version, which every result records.
 *
 * @return the version, e.g. "0.1.0", with "+dirty" for a build of uncommitted changes
 */
[[nodiscard]] std::string_view version();

} // namespace rfbench

#endif
