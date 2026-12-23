// The conformance suite on the FSH's replayed sessions. A replay refuses any command the recording does not hold next,
// so each check opens the recording of its own sequence; a check with no recording of its sequence is opted out.

#include <chrono>
#include <memory>
#include <string>
#include <vector>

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
using rfbench::plugins::fsh::FshOptions;
using rfbench::plugins::fsh::open_fsh;
namespace transport = rfbench::transport;
using namespace std::chrono_literals;

// The log of the device the fixture last opened.
struct Harness {
  std::shared_ptr<SpyLog> log;
};

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_FSH_DATA} / (std::string{name} + ".jsonl"); }

// The writes of the log, each without its line end: the commands as the plugin sent them.
std::vector<std::string> commands_of(SpyLog const &log) {
  std::vector<std::string> commands;
  for(auto const &entry : log.entries()) {
    if(entry.write) {
      commands.push_back(entry.data.substr(0, entry.data.find('\n')));
    }
  }
  return commands;
}

// The recording a check replays: the one of its own sequence, or nothing when there is none.
char const *recording_of(Check check) {
  switch(check) {
  case Check::schema:
  case Check::open_close:
  case Check::errors:
  case Check::module_abi:
    return "AFshOpens";
  case Check::read:
    return "AFshReadsBackEverySetting";
  case Check::write:
    return "AFshWritesEverySettingInOneWrite";
  case Check::acquire:
    return "AFshSweepsOnce";
  case Check::stop:
    return "AFshSweepOfTenSecondsReportsProgress";
  }
  return "AFshOpens";
}

// The options of a replayed open: no status poll, and no wait for what the recording does not hold.
FshOptions replay_options() {
  using namespace std::chrono_literals;
  FshOptions options;
  options.status_interval = 1h; // the hardware tests' value, so that open does not poll the status
  options.reply_limit = 500ms;
  options.poll_interval = 0ms;
  options.mode_reply_wait = 1ms;
  return options;
}

std::vector<Fixture> fixtures() {
  auto harness = std::make_shared<Harness>();

  Fixture fixture;
  fixture.label = "fsh";
  fixture.name = "fsh";
  fixture.module = RFBENCH_UT_MODULE_FSH;
  fixture.open = [harness](Check check, rfbench::device::Host &host,
                           rfbench::device::Progress &progress) -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    auto replayed = transport::replay(recording(recording_of(check)));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    harness->log = std::make_shared<SpyLog>();
    return open_fsh(std::make_unique<SpyStream>(std::move(*replayed), harness->log), host, progress, replay_options());
  };
  fixture.golden = "fsh";
  // The network analyzer's schema on the recording of the switch
  fixture.open_mode = [open =
                           fixture.open](std::string const &mode, rfbench::device::Host &host,
                                         rfbench::device::Progress &progress) -> rfbench::device::Result<std::unique_ptr<rfbench::device::Device>> {
    if(mode == "analyzer") {
      return open(Check::schema, host, progress);
    }
    auto replayed = transport::replay(recording("AFshSwitchesToTheNetworkAnalyzerAndBack"));
    if(!replayed.has_value()) {
      return std::unexpected(rfbench::device::to_device_error(replayed.error()));
    }
    auto device = open_fsh(std::move(*replayed), host, progress, replay_options());
    if(device.has_value()) {
      EXPECT_TRUE((*device)->write({{"mode", Value{mode}}}, progress).has_value());
    }
    return device;
  };
  fixture.unreachable_modes = {{"other", "the mode cannot be entered"}};
  fixture.sent = [harness] { return harness->log == nullptr ? std::vector<std::string>{} : commands_of(*harness->log); };
  // The open's queries; *CLS, the directory changes of the transducer read and the error queue change no setting
  fixture.read_only = {
      {"*IDN?", "the device's identity; it changes no setting"},
      {"*OPT?", "the device's options; it changes no setting"},
      {"*CLS", "it clears the status registers and changes no setting"},
      {"INST?", "the mode read; it changes no setting"},
      {"FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y:RLEV:"
       "OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:Y?;:UNIT:"
       "POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?",
       "queries of the current settings; they change no setting"},
      {"SYST:POW:SOUR?", "the power source query; it changes no setting"},
      {"SYST:POW:STAT?", "the power state query; it changes no setting"},
      {"MMEM:CDIR?", "the current-directory query; it changes no setting"},
      {"MMEM:CDIR '\\Public\\Transducers'", "the transducer read's directory change; it changes no setting"},
      {"SYST:ERR?", "the error-queue query; it changes no setting"},
      {"MMEM:CAT?", "the directory listing; it changes no setting"},
      {"MMEM:CDIR '\\Public'", "the directory restored after the transducer read; it changes no setting"},
      {"CORR:TRAN1:SEL?", "the transducer selection query; it changes no setting"},
      {"CORR:TRAN2:SEL?", "the transducer selection query; it changes no setting"},
      {"CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?", "the transducer state and unit queries; they change no setting"},
      {"SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?", "the GPS state queries; they change no setting"},
  };
  fixture.level_unit = rfbench::conformance::LevelUnit{.unit = "dBm", .doc = "an analyzer's level unit is dBm"};
  fixture.shapes_data_deviations = {{"ref_level", true, "the FSH's ref_level sets the input range"}};
  fixture.x_units = {{"spectrum", "Hz"}};
  // The values the unit tests write before a sweep (AFshSweepsOnce): the running state of acquire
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
  fixture.opt_outs = {
      {Check::read, "", "no recording of the check's sequence: no session replays read({}) right after open"},
      {Check::write, "", "no recording of the check's sequence: no session replays one-entry writes"},
      {Check::stop, "", "no recording of the check's sequence: no session replays idle, pause and close on one sweep"},
      {Check::stop, "cancel", "the marker actions are long-running and cancellable; no recording holds one cancelled"},
  };
  return {fixture};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
