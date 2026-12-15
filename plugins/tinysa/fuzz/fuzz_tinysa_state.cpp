// Fuzz target: a tinySA opened on a gated fake stream: each command releases the next prompt-terminated reply of the
// input. The first byte picks which discards drop a line; the call sequence is schema, read, write and an acquire that
// stops after one frame. The budget covers the two 300 ms drains of the open.
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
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

constexpr auto budget = std::chrono::milliseconds(900); // two drains of 300 ms and the calls after them
constexpr double start_hz = 88e6;
constexpr double stop_hz = 108e6;

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  if (size < 2) {
    return 0;
  }
  int const timeouts = data[0] % 3;
  auto const drops = static_cast<std::uint8_t>(data[0] >> 2U);
  std::string const input(text.data() + 1, size - 1);
  test_support::FuzzHost host;
  test_support::FuzzSink sink{budget};
  auto opened = plugins::tinysa::open_tinysa(std::make_unique<test_support::FuzzStream>(input, timeouts, drops, true), host, sink);
  if (!opened.has_value()) {
    return 0;
  }
  Device &device = **opened;
  std::ignore = device.schema();
  std::ignore = device.read({}, sink);
  std::ignore = device.write({{Id{"sweep.start"}, Value{start_hz}}, {Id{"sweep.stop"}, Value{stop_hz}}}, sink);
  std::ignore = device.acquire(sink);
  return 0;
}
