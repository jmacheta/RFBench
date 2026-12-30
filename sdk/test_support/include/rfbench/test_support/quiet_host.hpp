#ifndef RFBENCH_TEST_SUPPORT_QUIET_HOST_HPP
#define RFBENCH_TEST_SUPPORT_QUIET_HOST_HPP

#include "rfbench/device/device.hpp"

#include <filesystem>
#include <string>
#include <utility>

namespace rfbench::test_support {

/** A host that keeps no log. */
class QuietHost final : public device::Host {
public:
  /**
   * @param directory the data directory; by default one that does not exist, so nothing is read from or written to the disk
   */
  explicit QuietHost(std::filesystem::path directory = "rfbench-no-data-directory") : directory(std::move(directory)) {}

  void log(device::Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return directory; }

private:
  std::filesystem::path directory;
};

} // namespace rfbench::test_support

#endif
