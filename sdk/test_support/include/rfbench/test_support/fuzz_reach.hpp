#ifndef RFBENCH_TEST_SUPPORT_FUZZ_REACH_HPP
#define RFBENCH_TEST_SUPPORT_FUZZ_REACH_HPP

#include <atomic>

namespace rfbench::test_support {

/** How far the inputs of a device target came; the replay fails when none came to a frame, as the target then tests little. */
struct FuzzReach {
  std::atomic<int> runs = 0;
  std::atomic<int> frames = 0;
};

inline FuzzReach fuzz_reach; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the target and the replay share it

} // namespace rfbench::test_support

#endif
