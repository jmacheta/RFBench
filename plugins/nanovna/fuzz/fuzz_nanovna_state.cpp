// The low bit of the first byte picks the dialect, the next one an action; the rest is what the device answers.
#include "rfbench/plugins/nanovna/nanovna_device.hpp"
#include "rfbench/test_support/fuzz_device.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::nanovna;

namespace {

/** Gone when its bytes are used up, so that no call waits for its timeout. */
class Answers final : public transport::Stream {
public:
  explicit Answers(std::string bytes) : bytes{std::move(bytes)} {}

  transport::Result<void> write(std::string_view /*data*/) override { return {}; }

  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds /*timeout*/) override {
    if(delimiter == "\n") { // a line is read only to drain it
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "nothing to drain"});
    }
    auto const end = bytes.find(delimiter, position);
    if(end == std::string::npos) {
      return std::unexpected(transport::Error{.status = transport::Status::disconnected, .message = "the input ended"});
    }
    auto reply = bytes.substr(position, end + delimiter.size() - position);
    position += reply.size();
    return reply;
  }

  void discard_input() override {}

private:
  std::string bytes;
  std::size_t position = 0;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  if(size < 2) {
    return 0;
  }
  constexpr auto budget = std::chrono::milliseconds(300);
  bool const shell = (data[0] & 1U) != 0;
  bool const averages = (data[0] & 2U) != 0;
  test_support::QuietHost host;
  test_support::FuzzSink sink{budget};
  NanoVnaOptions const options{.dialect = shell ? Dialect::shell : Dialect::registers, .product = "fuzz", .max_frequency_hz = {}};
  auto opened = open_nanovna(std::make_unique<Answers>(std::string(data + 1, data + size)), options, host, sink);
  if(!opened.has_value()) {
    return 0;
  }
  Device &device = **opened;
  std::ignore = device.schema();
  std::ignore = device.read({}, sink);
  std::ignore = device.write({{Id{"sweep.points"}, Value{std::int64_t{2}}}}, sink);
  Values changes = {{Id{"generator.drive"}, Value{std::string{"1"}}}};
  if(shell) {
    changes = {{Id{"calibration.slot"}, Value{std::string{"1"}}}, {Id{"if_bandwidth"}, Value{1e3}}};
  } else if(averages) {
    changes = {{Id{"average.count"}, Value{std::int64_t{2}}}};
  }
  std::ignore = device.write(changes, sink);
  std::ignore = device.acquire(sink);
  return 0;
}
