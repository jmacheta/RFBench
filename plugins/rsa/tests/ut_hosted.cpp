// The rsa plugin in a plugin host, over the offline fake: open, a write, frames and close.

#include <filesystem>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/host/hosted.hpp"

namespace {

using namespace rfbench::device;

class Listener final : public Host, public Sink {
public:
  void log(Level /*level*/, std::string /*message*/) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
  void report(double /*fraction*/, std::string_view /*note*/) override {}
  void busy_until(std::chrono::steady_clock::time_point /*end*/, std::string_view /*note*/) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return frames.size() >= 3 ? StopReason::pause : StopReason::none; }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values /*values*/, std::uint64_t /*sequence*/) override {}
  void schema_changed() override {}

  std::vector<Frame> frames;
};

TEST(RsaHosted, TheOfflineDeviceRunsInAHost) {
  Listener listener;
  rfbench::host::HostedDriver driver{"rsa", RFBENCH_UT_MODULE_RSAFAKE, RFBENCH_UT_HOST_PROGRAM};
  auto device = driver.open("rsa:B010676", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  EXPECT_FALSE((*device)->schema().parameters.empty());
  auto const written = (*device)->write({{"ref_level", Value{-30.0}}}, listener);
  ASSERT_TRUE(written.has_value()) << written.error().message;
  EXPECT_EQ(std::get<double>(written->results.at(0).value), -30.0);
  auto const acquired = (*device)->acquire(listener);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_GE(listener.frames.size(), 3U);
  EXPECT_EQ(listener.frames.front().stream, "spectrum");
  EXPECT_FALSE(std::get<std::vector<float>>(listener.frames.front().channels.at(0).data).empty());
}

} // namespace
