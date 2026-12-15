// Fuzz target: SCPI over a fake stream whose replies are the input. The first bytes pick the dialect and how many
// timeouts the stream reports before it runs out of input (then it reports a disconnect), so no call waits long.
#include "rfbench/test_support/fuzz_stream.hpp"
#include "rfbench/transport/scpi.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  if (size < 2) {
    return 0;
  }
  rfbench::transport::ScpiDialect dialect;
  dialect.terminator = std::array<std::string, 3>{"\n", "\r", "\r\n"}[data[0] % 3];
  dialect.errors = (data[0] & 0x04U) != 0 ? rfbench::transport::ScpiErrors::event_status : rfbench::transport::ScpiErrors::queue;
  dialect.timeout = std::chrono::milliseconds(20);
  auto const timeouts = static_cast<int>(data[1] % 3);
  auto const drops = static_cast<std::uint8_t>(data[1] >> 2U);
  std::string const input(text.data() + 2, size - 2);
  rfbench::transport::Scpi scpi(std::make_unique<rfbench::test_support::FuzzStream>(input, timeouts, drops), dialect, [] { return false; });
  std::ignore = scpi.query("*IDN?");
  std::ignore = scpi.command("INIT");
  std::ignore = scpi.check_errors();
  std::ignore = scpi.poll("*OPC?", "1", std::chrono::milliseconds(20), std::chrono::milliseconds(0));
  std::ignore = scpi.read_reply(std::chrono::milliseconds(20));
  return 0;
}
