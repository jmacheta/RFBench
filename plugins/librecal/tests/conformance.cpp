// The conformance suite on the LibreCAL's replayed sessions. A replay refuses any command the recording does not hold
// next, so the write check opens the recording of its own sequence.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librecal/librecal_device.hpp"
#include "rfbench/transport/stream.hpp"
#include "spy.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
namespace transport = rfbench::transport;

std::vector<Fixture> fixtures() {
  auto sent = std::make_shared<std::vector<std::string>>();

  Fixture fixture;
  fixture.label = "librecal";
  fixture.name = "librecal";
  fixture.golden = "librecal";
  fixture.module = RFBENCH_UT_MODULE_LIBRECAL;
  fixture.open = [sent](Check check, rfbench::device::Host &host,
                        rfbench::device::Progress &progress) -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    std::string const name = check == Check::write ? "ALibreCalSwitchesAPort" : "ALibreCalReadsAllValues";
    auto replayed = transport::replay(std::filesystem::path{RFBENCH_UT_LIBRECAL_DATA} / (name + ".jsonl"));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    sent->clear();
    auto spy = std::make_unique<rfbench::librecal_spy::SpyStream>(std::move(*replayed), sent);
    return rfbench::plugins::librecal::open_librecal(std::move(spy), host, progress);
  };
  fixture.sent = [sent] { return *sent; };
  fixture.read_only = {
      {"*IDN?", "identity query"},        {":PORTS?", "port count query"},  {":COEFF:LIST?", "set list query"},
      {":PORT? 1", "port state query"},   {":PORT? 2", "port state query"}, {":PORT? 3", "port state query"},
      {":PORT? 4", "port state query"},   {":TEMP?", "temperature query"},  {":TEMPerature:STABLE?", "stability query"},
      {":HEATer:POWer?", "heater query"},
  };
  fixture.safe_writes = {{.id = "port[1].standard",
                          .value = Value{std::string{"open"}},
                          .out_of_range = std::nullopt,
                          .doc = "switching a standard is the module's purpose and changes nothing stored"}};
  fixture.opt_outs = {
      {Check::acquire, "", "librecal.md section 4: the module has no stream, so acquire delivers no frame"},
      {Check::stop, "", "librecal.md section 4: the module has no stream, so there is no frame to stop after; ut_librecal.cpp covers the stops"},
  };
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
