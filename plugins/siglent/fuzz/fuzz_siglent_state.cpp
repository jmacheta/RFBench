// The first byte picks how many timeouts the fake stream reports and which discards drop a line; the rest is its replies.
#include "rfbench/plugins/siglent/siglent_device.hpp"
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

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  if(size < 2) {
    return 0;
  }
  constexpr auto budget = std::chrono::milliseconds(300);
  std::string const text(data, data + size);
  int const timeouts = data[0] % 3;
  auto const drops = static_cast<std::uint8_t>(data[0] >> 2U);
  test_support::QuietHost host;
  test_support::FuzzSink sink{budget};
  plugins::siglent::SiglentOptions options;
  options.reply_limit = std::chrono::milliseconds(0);
  options.refusal_wait = std::chrono::milliseconds(0);
  options.settle_limit = std::chrono::milliseconds(0);
  auto opened = plugins::siglent::open_siglent(std::make_unique<test_support::FuzzStream>(text.substr(1), timeouts, drops), host, sink, options);
  if(!opened.has_value()) {
    return 0;
  }
  Device &device = **opened;
  std::ignore = device.schema();
  std::ignore = device.write({{Id{"continuous"}, Value{true}}, {Id{"unit.power"}, Value{std::string{"dBm"}}}}, sink);
  std::ignore = device.run(Id{"single_sweep"}, {}, sink);
  std::ignore = device.run(Id{"auto_tune"}, {}, sink);
  std::ignore = device.acquire(sink);
  return 0;
}
