#include <complex>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/file/file_device.hpp"
#include "rfbench/test_support/recording_dir.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
namespace device = rfbench::device;

RecordingDir const &recordings() {
  static RecordingDir const dir;
  return dir;
}

std::vector<Fixture> fixtures() {
  constexpr std::size_t samples = 100000;
  constexpr double middle_s = 0.05;
  constexpr double far_outside_s = 1.0e9;
  std::string const meta = R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1e6,"core:hw":"sim"},
    "captures":[{"core:sample_start":0,"core:frequency":1e8,"core:datetime":"2026-01-02T03:04:05.000000Z"}]})";
  recordings().write("conformance", meta, bytes_of(std::vector<std::complex<float>>(samples)));

  Fixture player;
  player.label = "file_recording";
  player.name = "file";
  player.golden = "file";
  player.module = RFBENCH_UT_MODULE_FILE;
  player.open = [](Check, device::Host &host, device::Progress &progress) {
    rfbench::plugins::file::FileDriver driver{recordings().path};
    return driver.open("file:conformance", host, progress);
  };
  player.x_units = {{"rx", "s"}};
  player.running = rfbench::conformance::Running{.values = {{"continuous", device::Value{true}}}, .action = std::nullopt};
  player.safe_writes = {
      {"position", device::Value{middle_s}, device::Value{far_outside_s}, "a position outside the file is coerced to its end"},
      {"loop", device::Value{false}, std::nullopt, "an in-range write the device accepts"},
      {"continuous", device::Value{false}, std::nullopt, "an in-range write the device accepts"},
  };
  player.opt_outs = {{Check::open_close, "", "no device sits behind a recording; open and close only read the files"},
                     {Check::stop, "cancel", "the device has no cancellable action"}};
  std::string const two = R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1e6,"core:num_channels":2},
    "captures":[{"core:sample_start":0,"core:frequency":1e8}]})";
  recordings().write("channels", two, bytes_of(std::vector<std::complex<float>>(2 * samples)));
  Fixture channels = player; // with the choice of the channel
  channels.label = "file_channels";
  channels.golden = "";
  channels.open = [](Check, device::Host &host, device::Progress &progress) {
    rfbench::plugins::file::FileDriver driver{recordings().path};
    return driver.open("file:channels", host, progress);
  };
  return {player, channels};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
