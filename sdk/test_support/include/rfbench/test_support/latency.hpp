#ifndef RFBENCH_TEST_SUPPORT_LATENCY_HPP
#define RFBENCH_TEST_SUPPORT_LATENCY_HPP

#include <chrono>
#include <cstdlib>

namespace rfbench::test_support {

/** `limit` on a PC, ten times that where CI is set: a shared runner takes the processor away for longer than most limits. */
[[nodiscard]] inline std::chrono::milliseconds latency(std::chrono::milliseconds limit) {
  return std::getenv("CI") == nullptr ? limit : 10 * limit; // NOLINT(concurrency-mt-unsafe): no test sets the environment beside it
}

} // namespace rfbench::test_support

#endif // RFBENCH_TEST_SUPPORT_LATENCY_HPP
