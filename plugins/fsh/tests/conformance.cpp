#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "fake_fsh.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/transport/stream.hpp"
#include "spy.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
using rfbench::device::Value;
using rfbench::fsh_spy::SpyLog;
using rfbench::fsh_spy::SpyStream;
using rfbench::fsh_test::fake_state;
using rfbench::fsh_test::FakeFsh;
using rfbench::fsh_test::keep_settings;
using rfbench::plugins::fsh::FshOptions;
using rfbench::plugins::fsh::open_fsh;
using namespace std::chrono_literals;

// Of the device the fixture last opened.
struct Harness {
  std::shared_ptr<SpyLog> log;
};

// What was sent besides queries.
std::vector<std::string> commands_of(SpyLog const &log) {
  std::vector<std::string> commands;
  for(auto const &entry : log.entries()) {
    if(entry.write && !entry.data.substr(0, entry.data.find(' ')).contains('?')) {
      commands.push_back(entry.data.substr(0, entry.data.find('\n')));
    }
  }
  return commands;
}

FshOptions fast() {
  FshOptions options;
  options.reply_limit = 500ms;
  options.poll_interval = 1ms;
  options.mode_reply_wait = 1ms;
  return options;
}

std::vector<Fixture> fixtures() {
  auto harness = std::make_shared<Harness>();

  Fixture fixture;
  fixture.label = "fsh";
  fixture.name = "fsh";
  fixture.module = RFBENCH_UT_MODULE_FSH;
  fixture.open = [harness](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    auto state = fake_state();
    keep_settings(*state);
    harness->log = std::make_shared<SpyLog>();
    return open_fsh(std::make_unique<SpyStream>(std::make_unique<FakeFsh>(state), harness->log), host, progress, fast());
  };
  fixture.golden = "fsh";
  fixture.unreachable_modes = {"other"};
  fixture.sent = [harness] { return harness->log == nullptr ? std::vector<std::string>{} : commands_of(*harness->log); };
  // *CLS, the directory changes of the transducer read and the error queue change no setting
  fixture.read_only = {
      "*IDN?",
      "*OPT?",
      "*CLS",
      "INST?",
      ("FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y:RLEV:"
       "OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:Y?;:UNIT:"
       "POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?"),
      "SYST:POW:SOUR?",
      "SYST:POW:STAT?",
      "MMEM:CDIR?",
      "MMEM:CDIR '\\Public\\Transducers'",
      "SYST:ERR?",
      "MMEM:CAT?",
      "MMEM:CDIR '\\Public'",
      "CORR:TRAN1:SEL?",
      "CORR:TRAN2:SEL?",
      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
      "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?"};
  fixture.level_unit = "dBm";
  fixture.shapes_data_deviations = {{"ref_level", true}};
  fixture.x_units = {{"spectrum", "Hz"}};
  // The values the unit tests write before a sweep (AFshSweepsOnce).
  fixture.running = rfbench::conformance::Running{.values = {{"sweep.center", Value{433.92e6}},
                                                             {"sweep.span", Value{2e6}},
                                                             {"rbw.auto", Value{false}},
                                                             {"rbw", Value{30e3}},
                                                             {"vbw.auto", Value{true}},
                                                             {"trace[1].mode", Value{std::string{"clear_write"}}},
                                                             {"trace[1].average_count", Value{std::int64_t{1}}},
                                                             {"ref_level", Value{-30.0}},
                                                             {"attenuation.auto", Value{false}},
                                                             {"attenuation", Value{10.0}},
                                                             {"preamp", Value{false}},
                                                             {"sweep_time.auto", Value{true}}},
                                                  .action = std::nullopt};
  fixture.opt_outs = {{Check::stop, "cancel", "the fake ends a marker action's sweep at once"}};
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
