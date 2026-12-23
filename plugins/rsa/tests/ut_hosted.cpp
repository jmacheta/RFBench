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

// The 2-D frames of the DPX cross the host's pipe whole: the y axis and width × height values.
TEST(RsaHosted, TheDpxFramesCrossTheHost) {
  Listener listener;
  rfbench::host::HostedDriver driver{"rsa", RFBENCH_UT_MODULE_RSAFAKE, RFBENCH_UT_HOST_PROGRAM};
  auto device = driver.open("rsa:B010676", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  ASSERT_TRUE((*device)->write({{"mode", Value{std::string{"dpx"}}}, {"dpx.spectrogram", Value{true}}}, listener).has_value());
  ASSERT_TRUE((*device)->acquire(listener).has_value());
  ASSERT_GE(listener.frames.size(), 3U);
  Frame const &persistence = listener.frames.at(1);
  EXPECT_EQ(persistence.stream, "persistence");
  ASSERT_TRUE(persistence.y.has_value());
  EXPECT_EQ(std::get<Grid>(persistence.y->points).count, 201U);
  auto const &bitmap = std::get<std::vector<float>>(persistence.channels.at(0).data);
  ASSERT_EQ(bitmap.size(), 801U * 201U);
  EXPECT_GT(bitmap.at((75 * 801) + 400), 1000.0F) << "the tone's hits";
  Frame const &spectrogram = listener.frames.at(2);
  EXPECT_EQ(spectrogram.stream, "spectrogram");
  EXPECT_EQ(std::get<std::vector<double>>(spectrogram.y->points).size(), 20U);
}

} // namespace
