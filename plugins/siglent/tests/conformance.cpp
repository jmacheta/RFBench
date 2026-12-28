#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "fake_siglent.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/siglent/siglent_device.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::siglent_fake::Instrument;
using namespace std::chrono_literals;

rfbench::plugins::siglent::SiglentOptions fast() {
  rfbench::plugins::siglent::SiglentOptions options;
  options.poll_interval = 1ms;
  options.reply_limit = 100ms;
  options.refusal_wait = 20ms;
  return options;
}

struct Harness {
  std::shared_ptr<Instrument> instrument;
};

std::vector<std::string> commands_of(Instrument const &instrument) {
  std::vector<std::string> commands;
  std::ranges::copy_if(instrument.sent, std::back_inserter(commands), [](std::string const &line) { return !line.contains('?'); });
  return commands;
}

Fixture fixture_of(std::shared_ptr<Harness> const &harness, std::string const &label, std::string const &mode) {
  Fixture fixture;
  fixture.label = label;
  fixture.name = "siglent";
  fixture.golden = label;
  fixture.module = RFBENCH_UT_MODULE_SIGLENT;
  fixture.open = [harness, mode](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    harness->instrument = std::make_shared<Instrument>();
    harness->instrument->mode = mode;
    return rfbench::plugins::siglent::open_siglent(std::make_unique<rfbench::siglent_fake::Stream>(harness->instrument), host, progress, fast());
  };
  fixture.sent = [harness] { return harness->instrument == nullptr ? std::vector<std::string>{} : commands_of(*harness->instrument); };
  fixture.read_only = {{"*CLS", "it clears the status registers and changes no setting"}};
  fixture.running = rfbench::conformance::Running{.values = {{"continuous", Value{true}}}, .action = std::nullopt};
  fixture.opt_outs = {{Check::stop, "cancel", "it has no action that can be cancelled"}};
  return fixture;
}

std::vector<Fixture> fixtures() {
  auto const harness = std::make_shared<Harness>();
  auto analyzer = fixture_of(harness, "siglent", "SA");
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.shapes_data_deviations = {{"ref_level", true, "the reference level sets the attenuation"}};
  analyzer.safe_writes = {
      {"sweep.center", Value{1.0e9}, Value{1.0e12}, "FREQ:CENT"},
      {"rbw", Value{1.0e5}, std::nullopt, "BWID"},
      {"attenuation", Value{10.0}, Value{500.0}, "POW:ATT"},
      {"detector", Value{std::string{"sample"}}, std::nullopt, "DET:TRAC1"},
      {"unit.power", Value{std::string{"dBµV"}}, std::nullopt, "UNIT:POW"},
  };
  auto network = fixture_of(harness, "siglent_vna", "VNA");
  network.golden = "";
  network.x_units = {{"s_parameters", "Hz"}};
  network.safe_writes = {
      {"sweep.start", Value{1.0e6}, Value{1.0e12}, "FREQ:STAR"},
      {"sweep.points", Value{std::int64_t{401}}, Value{std::int64_t{9999}}, "SWE:POIN"},
      {"average.enabled", Value{true}, std::nullopt, "AVER:STAT"},
  };
  return {analyzer, network};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
