#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "fake_esr.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/esr/esr_device.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::esr_fake::Instrument;
using namespace std::chrono_literals;

rfbench::plugins::esr::EsrOptions fast() {
  rfbench::plugins::esr::EsrOptions options;
  options.poll_interval = 1ms;
  options.reading_interval = 5ms;
  options.reply_limit = 20ms;
  options.refusal_wait = 5ms;
  return options;
}

struct Harness {
  std::shared_ptr<Instrument> instrument;
};

/** What was sent besides queries; the format of their replies is part of a query. */
std::vector<std::string> commands_of(Instrument const &instrument) {
  std::vector<std::string> commands;
  for(auto const &line : instrument.sent) {
    bool const query = line.starts_with("FORM ") ? line.contains(";:TRAC") : line.contains('?');
    if(!query) {
      commands.push_back(line);
    }
  }
  return commands;
}

std::vector<Fixture> fixtures() {
  auto harness = std::make_shared<Harness>();
  Fixture receiver;
  receiver.label = "esr_receiver";
  receiver.name = "esr";
  receiver.golden = "esr";
  receiver.module = RFBENCH_UT_MODULE_ESR;
  receiver.open = [harness](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    harness->instrument = std::make_shared<Instrument>();
    return rfbench::plugins::esr::open_esr(std::make_unique<rfbench::esr_fake::Stream>(harness->instrument), host, progress, fast());
  };
  receiver.sent = [harness] { return harness->instrument == nullptr ? std::vector<std::string>{} : commands_of(*harness->instrument); };
  receiver.read_only = {{"*CLS", "it clears the status registers and changes no setting"}};
  receiver.x_units = {{"scan", "Hz"}, {"level", "s"}};
  receiver.shapes_data_deviations = {{"ref_level", false, "the bottom of the grid moves no level"}};
  receiver.running = rfbench::conformance::Running{.values = {{"continuous", Value{true}}}, .action = std::nullopt};
  receiver.safe_writes = {
      {"receiver.frequency", Value{30.0e6}, Value{1.0e12}, "FREQ:CENT"},
      {"receiver.attenuation", Value{20.0}, Value{500.0}, "INP:ATT"},
      {"detector", Value{std::string{"quasi_peak"}}, std::nullopt, "DET1"},
      {"unit.power", Value{std::string{"dBm"}}, std::nullopt, "CALC:UNIT:POW"},
  };
  receiver.opt_outs = {{Check::stop, "cancel", "the peak list of the fixture is empty; the unit test cancels a final measurement"}};

  Fixture analyzer = receiver;
  analyzer.label = "esr_analyzer";
  analyzer.golden = "";
  analyzer.open = [harness](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    harness->instrument = std::make_shared<Instrument>();
    harness->instrument->mode = "SAN";
    return rfbench::plugins::esr::open_esr(std::make_unique<rfbench::esr_fake::Stream>(harness->instrument), host, progress, fast());
  };
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.shapes_data_deviations = {{"ref_level", true, "the reference level sets the attenuation"}};
  analyzer.safe_writes = {
      {"sweep.center", Value{1.0e9}, Value{1.0e12}, "FREQ:CENT"},
      {"sweep.points", Value{std::int64_t{1001}}, Value{std::int64_t{1}}, "SWE:POIN"},
      {"rbw", Value{1.0e5}, std::nullopt, "BAND"},
      {"trigger.slope", Value{std::string{"falling"}}, std::nullopt, "TRIG:SLOP"},
  };
  return {receiver, analyzer};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
