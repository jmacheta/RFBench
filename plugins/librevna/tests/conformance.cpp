// The conformance suite on the LibreVNA's offline device: the scripted fake of its device protocol (fake_device.hpp). Its
// call log is the packets the plugin sent, each as its packet name and its payload bytes.

#include <format>
#include <memory>
#include <string>
#include <vector>

#include "fake_device.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_device.hpp"
#include "rfbench/plugins/librevna/librevna_protocol.hpp"

namespace {

using namespace rfbench::plugins::librevna;
using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::device::Values;
using rfbench::librevna_test::FakeDevice;
using rfbench::librevna_test::FakeLink;

// The fake of the device the fixture last opened; the call log reads it.
struct Harness {
  std::shared_ptr<FakeDevice> fake;
};

// One packet as the call log writes it: its name, then its payload bytes in hex.
std::string format_packet(Packet const &packet) {
  std::string text{packet_name(packet.type)};
  for (auto const byte : packet.payload) {
    text += std::format(" {:02x}", byte);
  }
  return text;
}

std::vector<Fixture> fixtures() {
  auto harness = std::make_shared<Harness>();

  Fixture fixture;
  fixture.label = "librevna";
  fixture.name = "librevna";
  fixture.module = RFBENCH_UT_MODULE_LIBREVNA;
  fixture.open = [harness](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    harness->fake = std::make_shared<FakeDevice>();
    return open_librevna(std::make_unique<FakeLink>(harness->fake), host, progress, LibreVnaOptions{});
  };
  fixture.sent = [harness] {
    std::vector<std::string> log;
    if (harness->fake != nullptr) {
      for (auto const &packet : harness->fake->sent_packets()) {
        log.push_back(format_packet(packet));
      }
    }
    return log;
  };
  // device protocol requests only: the device answers them and changes nothing
  fixture.read_only = {
      {"RequestDeviceInfo", "the device answers it and changes nothing"},
      {"RequestDeviceStatus", "the device answers it and changes nothing"},
      {"RequestDeviceConfiguration", "the device answers it and changes nothing"},
      {"RequestSourceCal", "the device answers it and changes nothing"},
      {"RequestReceiverCal", "the device answers it and changes nothing"},
      {"RequestFrequencyCorrection", "the device answers it and changes nothing"},
  };
  fixture.x_units = {{"s_parameters", "Hz"}, {"spectrum", "Hz"}};
  fixture.safe_writes = {
      {"sweep.points", Value{std::int64_t{51}}, Value{std::int64_t{0}}, "the device accepts it and coerces out-of-range values"},
      {"if_bandwidth", Value{2000.0}, std::nullopt, "the device accepts it and coerces out-of-range values"},
      {"reference.output", Value{std::string{"10"}}, std::nullopt, "the device accepts it and coerces out-of-range values"},
  };
  fixture.opt_outs = {{Check::stop, "cancel", "its only action, single_sweep, arms a sweep and returns"}};
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
