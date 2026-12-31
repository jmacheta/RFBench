// The first byte picks how many timeouts the fake stream reports and which discards drop a line; the rest is its replies.
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/fuzz_device.hpp"
#include "rfbench/test_support/fuzz_stream.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>

using namespace rfbench;
using namespace rfbench::device;

namespace {

constexpr auto budget = std::chrono::milliseconds(300); // every call after it is told to close
constexpr double center_hz = 433.92e6;
constexpr double step_hz = 30e3;

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  if(size < 2) {
    return 0;
  }
  int const timeouts = data[0] % 3;
  auto const drops = static_cast<std::uint8_t>(data[0] >> 2U);
  std::string const input(text.data() + 1, size - 1);
  test_support::QuietHost host;
  test_support::FuzzSink sink{budget};
  plugins::fsh::FshOptions options; // no time is spent waiting for a reply that will not come
  options.reply_limit = std::chrono::milliseconds(0);
  options.mode_reply_wait = std::chrono::milliseconds(0);
  options.mode_switch_limit = std::chrono::milliseconds(0);
  auto opened = plugins::fsh::open_fsh(std::make_unique<test_support::FuzzStream>(input, timeouts, drops), host, sink, options);
  if(!opened.has_value()) {
    return 0;
  }
  Device &device = **opened;
  std::ignore = device.schema();
  std::ignore = device.read({}, sink);
  std::ignore = device.write({{Id{"sweep.center"}, Value{center_hz}}, {Id{"rbw.auto"}, Value{false}}, {Id{"rbw"}, Value{step_hz}}}, sink);
  constexpr double down_db = 3;
  Values const marker = {{Id{"frequency"}, Value{center_hz}}};
  std::ignore = device.run(Id{"noise_marker"}, marker, sink);
  std::ignore = device.run(Id{"frequency_counter"}, marker, sink);
  std::ignore = device.run(Id{"ndb_down"}, {marker.front(), {Id{"db"}, Value{down_db}}}, sink);
  std::ignore = device.acquire(sink);
  return 0;
}
