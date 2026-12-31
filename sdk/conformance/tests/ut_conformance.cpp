// Each check must pass a device that keeps every rule and fail one that breaks its rule.

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;
namespace device = rfbench::device;
using device::Access;
using device::Outcome;
using device::Parameter;
using device::StopReason;
using device::Type;
using device::Value;
using device::Values;

using Log = std::shared_ptr<std::vector<std::string>>;

Parameter parameter(std::string id, Type type, std::string tag = "", std::string unit = "") {
  Parameter out;
  out.id = std::move(id);
  out.type = type;
  out.tag = std::move(tag);
  out.unit = std::move(unit);
  out.group = "g";
  return out;
}

// Keeps every rule while `fault` is empty; `log` is what it "sent".
class ScriptedDevice final : public device::Device {
public:
  ScriptedDevice(std::string fault, Log log) : fault(std::move(fault)), log(std::move(log)) {}

  device::Schema schema() override {
    if(is("schema sends")) {
      log->emplace_back("SET 1");
    }
    device::Schema out;
    out.groups = {{.id = "g", .label = "G", .parent = ""}};
    Parameter level = parameter("level", Type::real);
    level.ranges = {{.min = 0, .max = 10, .step = 0}};
    level.shapes_data = true;
    Parameter mode = parameter("mode", Type::choice);
    mode.choices = {{.id = "a", .label = "A", .tag_value = ""}, {.id = "b", .label = "B", .tag_value = ""}};
    Parameter rbw = parameter("rbw", Type::real, "spectrum.rbw", "Hz");
    rbw.access = Access::read;
    rbw.shapes_data = true;
    out.parameters = {level, mode, rbw};
    device::Action action;
    action.id = "go";
    action.long_running = true;
    action.cancellable = true;
    out.actions = {action};
    out.streams = {{.id = "s", .label = "S", .kind = device::StreamKind::trace, .channels = {"c"}, .group = "g", .source = {}}};
    if((is("a write changes the schema silently") && this->mode == "b") || (is("acquire changes the schema silently") && acquired)) {
      out.parameters[0].ranges.front().max = 11;
    }
    break_schema(out);
    return out;
  }

  device::Result<Values> read(std::span<device::Id const> ids, device::Progress & /*progress*/) override {
    if(is("read throws")) {
      throw std::runtime_error("lost the port");
    }
    if(is("read throws an int")) {
      throw 1; // NOLINT(hicpp-exception-baseclass): what a plugin may do
    }
    if(is("read fails")) {
      return std::unexpected(device::Error{.code = device::Code::io_error, .message = "no reply", .id = ""});
    }
    Values all{{"level", Value{level}}, {"mode", Value{mode}}, {"rbw", Value{100.0}}};
    if(is("read misses a value")) {
      all.pop_back();
    }
    if(is("read has the wrong type")) {
      all[2].second = Value{std::string{"100"}};
    }
    if(is("read has an unknown choice")) {
      all[1].second = Value{std::string{"z"}};
    }
    if(is("read is out of range")) {
      all[0].second = Value{11.0};
    }
    if(ids.empty() || is("read of one gives all")) {
      return all;
    }
    Values out;
    for(auto const &entry : all) {
      if(std::ranges::contains(ids, entry.first)) {
        out.push_back(entry);
      }
    }
    return out;
  }

  device::Result<device::WriteReport> write(Values const &changes, device::Progress & /*progress*/) override {
    if(is("write fails")) {
      return std::unexpected(device::Error{.code = device::Code::io_error, .message = "no reply", .id = ""});
    }
    device::WriteReport report;
    for(auto const &[id, asked] : changes) {
      report.results.push_back(write_one(id, asked, report.changed));
    }
    report.settings_sequence = sequence;
    return report;
  }

  device::Result<Values> run(device::Id const &action, Values const & /*arguments*/, device::Progress &progress) override {
    if(action != "go") {
      if(is("any action runs")) {
        return Values{};
      }
      return std::unexpected(device::Error{.code = device::Code::unsupported, .message = "no action", .id = action});
    }
    for(int step = 0; step < 100; ++step) {
      if(!is("go reports nothing")) {
        progress.report(0.5, "going");
      }
      if(progress.stop_requested() == StopReason::cancel && !is("go ignores a cancel")) {
        return std::unexpected(device::Error{.code = device::Code::cancelled, .message = "cancelled", .id = action});
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Values{};
  }

  device::Result<void> acquire(device::Sink &sink) override {
    acquired = true;
    if(is("acquire fails")) {
      return std::unexpected(device::Error{.code = device::Code::io_error, .message = "no sweep", .id = ""});
    }
    while(sink.stop_requested() == StopReason::none) {
      if(is("deaf between frames")) {
        std::this_thread::sleep_for(rfbench::test_support::latency(std::chrono::milliseconds(150)));
      }
      if(!is("no frame")) {
        sink.frame(make_frame());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if(is("slow to stop")) {
      std::this_thread::sleep_for(rfbench::test_support::latency(std::chrono::milliseconds(150)));
    }
    return {};
  }

private:
  [[nodiscard]] bool is(std::string_view name) const { return fault == name; }

  void break_schema(device::Schema &out) const {
    auto &level = out.parameters[0];
    auto &mode = out.parameters[1];
    auto &rbw = out.parameters[2];
    if(is("two parameters share an id")) {
      mode.id = "level";
    } else if(is("min above max")) {
      level.ranges = {{.min = 10, .max = 0, .step = 0}};
    } else if(is("negative step")) {
      level.ranges = {{.min = 0, .max = 10, .step = -1}};
    } else if(is("ranges on a choice")) {
      mode.ranges = level.ranges;
      mode.allowed = {1};
    } else if(is("a choice without choices")) {
      mode.choices.clear();
    } else if(is("two choices share an id")) {
      mode.choices[1].id = "a";
    } else if(is("choices on a number")) {
      level.choices = mode.choices;
    } else if(is("applies with no parameter")) {
      level.applies_when = device::AppliesWhen{.id = "colour", .values = {"a"}};
    } else if(is("applies with itself")) {
      mode.applies_when = device::AppliesWhen{.id = "mode", .values = {"a"}};
    } else if(is("applies without values")) {
      level.applies_when = device::AppliesWhen{.id = "mode", .values = {}};
    } else if(is("applies with an unknown value")) {
      level.applies_when = device::AppliesWhen{.id = "mode", .values = {"z"}};
    } else if(is("a default of another type")) {
      level.default_value = device::Value{true};
    } else if(is("columns on a number")) {
      level.columns = {"x"};
    } else if(is("units without columns")) {
      level.column_units = {"Hz"};
    } else if(is("two groups share an id")) {
      out.groups.push_back(out.groups.front());
    } else if(is("a group without its parent")) {
      out.groups.push_back({.id = "h", .label = "H", .parent = "nowhere"});
    } else if(is("names of no group")) {
      level.group = "nowhere";
      out.actions[0].group = "nowhere";
      out.streams[0].group = "nowhere";
    } else if(is("unknown tag")) {
      rbw.tag = "spectrum.colour";
    } else if(is("tag on another id")) {
      level.tag = "spectrum.rbw";
    } else if(is("wrong unit")) {
      rbw.unit = "s";
    } else if(is("wrong shapes_data")) {
      rbw.shapes_data = false;
    } else if(is("ref level without a unit")) {
      rbw = parameter("ref_level", Type::real, "spectrum.ref_level", "dBm");
      rbw.access = Access::read;
    } else if(is("unknown action tag")) {
      out.actions[0].tag = "spectrum.dance";
    } else if(is("action tag on another id")) {
      out.actions[0].tag = "spectrum.single_sweep";
    } else if(is("two actions share an id")) {
      out.actions.push_back(out.actions.front());
    } else if(is("two streams share an id")) {
      out.streams.push_back(out.streams.front());
    } else if(is("auto of no parameter")) {
      mode.auto_of = "colour";
    } else if(is("auto on a number")) {
      level.auto_of = "mode";
    } else if(is("an argument without choices")) {
      out.actions[0].arguments = {parameter("how", Type::choice)};
    } else if(is("two results share an id")) {
      out.actions[0].results = {parameter("n", Type::real), parameter("n", Type::real)};
    } else if(is("a stream without channels")) {
      out.streams[0].channels.clear();
    } else if(is("two channels share an id")) {
      out.streams[0].channels = {"c", "c"};
    } else if(is("more labels than channels")) {
      out.streams[0].channel_labels = {"one", "two"};
    } else if(is("a source")) {
      out.streams[0].source = "iq";
    } else if(is("go is not cancellable")) {
      out.actions[0].cancellable = false;
      out.actions[0].long_running = false;
    }
  }

  device::WriteResult write_one(device::Id const &id, Value const &asked, Values &changed) {
    auto const refused = [&](Value held) {
      if(is("a refused write sends")) {
        log->emplace_back("SET 2");
      }
      Outcome const answered = is("a refused write applies") ? Outcome::applied : Outcome::rejected;
      return device::WriteResult{.id = id, .outcome = answered, .value = std::move(held), .message = "refused"};
    };
    if(id == "level") {
      double const number = std::get<double>(asked);
      double taken = std::clamp(number, 0.0, 10.0);
      Outcome const outcome = taken == number ? Outcome::applied : Outcome::coerced;
      if(outcome == Outcome::coerced) {
        if(is("out of range applies")) {
          return {.id = id, .outcome = Outcome::applied, .value = asked, .message = ""};
        }
        if(is("coerced to no limit")) {
          taken = 7;
        }
        if(is("out of range is rejected and sends")) {
          log->emplace_back("SET 3");
          return {.id = id, .outcome = Outcome::rejected, .value = Value{level}, .message = "too high"};
        }
      }
      if(is("applied to another value")) {
        taken -= 0.5;
      }
      level = taken;
      if(!is("the sequence stays")) {
        ++sequence;
      }
      if(!is("not in changed")) {
        changed.emplace_back(id, Value{is("changed differs") ? taken + 1 : taken});
      }
      Outcome const said = is("coerced to what was asked") && outcome == Outcome::applied ? Outcome::coerced : outcome;
      return {.id = id, .outcome = said, .value = Value{taken}, .message = ""};
    }
    if(id == "mode" && (std::get<std::string>(asked) == "a" || std::get<std::string>(asked) == "b")) {
      mode = std::get<std::string>(asked);
      if(is("the sequence moves")) {
        ++sequence;
      }
      changed.emplace_back(id, Value{mode});
      return {.id = id, .outcome = Outcome::applied, .value = Value{mode}, .message = ""};
    }
    if(id == "rbw" && is("a read-only write is taken")) {
      return {.id = id, .outcome = Outcome::coerced, .value = Value{100.0}, .message = ""};
    }
    return refused(id == "mode" ? Value{mode} : Value{});
  }

  [[nodiscard]] device::Frame make_frame() const {
    device::Frame frame;
    frame.stream = is("frame of an unknown stream") ? "t" : "s";
    frame.settings_sequence = is("frame from the future") ? sequence + 1 : sequence;
    if(is("the frames stay at the first sequence")) {
      frame.settings_sequence = 1;
    }
    frame.x = device::Axis{.points = device::Grid{.start = 0, .stop = 1, .count = 2}, .unit = is("wrong x unit") ? "s" : "Hz"};
    frame.channels = {
        device::Channel{.id = is("wrong channel") ? "d" : "c", .unit = "dBm", .data = std::vector<float>(is("short channel") ? 1 : 2, -1.0F)}};
    frame.provenance = {{device::Id{"rbw"}, Value{1.0}}};
    if(!is("a setting missing from the frame")) {
      frame.provenance.emplace_back("level", Value{is("the frames keep an old value") ? 1.0 : level});
    }
    return frame;
  }

  std::string fault;
  Log log;
  double level = 1;
  std::string mode = "a";
  std::uint64_t sequence = 1;
  bool acquired = false;
};

Fixture fixture(std::string const &fault) {
  auto const log = std::make_shared<std::vector<std::string>>();
  Fixture out;
  out.label = "scripted";
  out.name = "device_test";
  out.module = RFBENCH_UT_MODULE_OK;
  out.open = [fault, log](Check, device::Host &, device::Progress &) -> device::Result<std::unique_ptr<device::Device>> {
    log->emplace_back(fault == "open changes a setting" ? "SET 0" : "ID?");
    if(fault == "open fails") {
      return std::unexpected(device::Error{.code = device::Code::io_error, .message = "no device", .id = ""});
    }
    return std::make_unique<ScriptedDevice>(fault, log);
  };
  out.sent = [log] { return *log; };
  out.read_only = {"ID?"};
  out.safe_writes = {{.id = "level", .value = Value{5.0}, .out_of_range = Value{20.0}, .doc = ""},
                     {.id = "mode", .value = Value{std::string{"b"}}, .out_of_range = std::nullopt, .doc = ""}};
  out.x_units = {{.stream = "s", .unit = "Hz"}};
  out.cancel_action = rfbench::conformance::CancelAction{.id = "go", .arguments = {}};
  out.stop_limit = std::chrono::milliseconds(100);
  out.first_frame_limit = std::chrono::milliseconds(200);
  return out;
}

// Kept from failing this test.
std::string failures(Fixture const &target, Check check) {
  testing::TestPartResultArray results;
  {
    testing::ScopedFakeTestPartResultReporter const reporter{testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &results};
    rfbench::conformance::run(target, check);
  }
  std::string out;
  for(int index = 0; index < results.size(); ++index) {
    if(results.GetTestPartResult(index).failed()) {
      out += results.GetTestPartResult(index).message();
      out += '\n';
    }
  }
  return out;
}

TEST(Conformance, ADeviceThatKeepsEveryRulePassesEveryCheck) {
  for(auto const check : {Check::schema, Check::open_close, Check::read, Check::write, Check::acquire, Check::stop, Check::errors, Check::module_abi,
                          Check::random_writes}) {
    EXPECT_EQ(failures(fixture(""), check), "") << static_cast<int>(check);
  }
}

struct Broken {
  Check check;
  std::string fault;
  std::string message;
};

TEST(Conformance, EveryCheckFailsOnADeviceThatBreaksItsRule) {
  std::vector<Broken> const broken{
      {Check::schema, "open fails", "open failed: no device"},
      {Check::schema, "schema sends", "schema() sends a command"},
      {Check::schema, "two parameters share an id", "parameter id level is not unique"},
      {Check::schema, "min above max", "a range with min above max"},
      {Check::schema, "negative step", "a range with a negative step"},
      {Check::schema, "ranges on a choice", "ranges on a non-numeric parameter"},
      {Check::schema, "a choice without choices", "a choice parameter without choices"},
      {Check::schema, "two choices share an id", "two choices share an id"},
      {Check::schema, "choices on a number", "choices on a non-choice parameter"},
      {Check::schema, "a default of another type", "a default value it does not take"},
      {Check::schema, "columns on a number", "columns on a non-table parameter"},
      {Check::schema, "units without columns", "not one label and one unit per column"},
      {Check::schema, "applies with no parameter", "applies_when names no other parameter: colour"},
      {Check::schema, "applies with itself", "applies_when names no other parameter: mode"},
      {Check::schema, "applies without values", "applies_when without values"},
      {Check::schema, "applies with an unknown value", "applies_when value z is not one mode can hold"},
      {Check::schema, "two groups share an id", "group id g is not unique"},
      {Check::schema, "a group without its parent", "group h has no parent nowhere"},
      {Check::schema, "names of no group", "s names no group nowhere"},
      {Check::schema, "unknown tag", "which the device model does not define"},
      {Check::schema, "tag on another id", "its id is not one the tag table names"},
      {Check::schema, "wrong unit", "has the wrong unit for spectrum.rbw"},
      {Check::schema, "wrong shapes_data", "has the wrong shapes_data"},
      {Check::schema, "ref level without a unit", "no level unit"},
      {Check::schema, "unknown action tag", "go carries tag spectrum.dance"},
      {Check::schema, "action tag on another id", "its id is not one the tag table names"},
      {Check::schema, "two actions share an id", "action id go is not unique"},
      {Check::schema, "two streams share an id", "stream id s is not unique"},
      {Check::schema, "auto of no parameter", "auto_of names no other parameter: colour"},
      {Check::schema, "auto on a number", "auto_of on a parameter that is no boolean"},
      {Check::schema, "an argument without choices", "a choice parameter without choices"},
      {Check::schema, "two results share an id", "argument or result id n is not unique"},
      {Check::schema, "a stream without channels", "a stream without channels"},
      {Check::schema, "two channels share an id", "two channels share an id"},
      {Check::schema, "more labels than channels", "not one label per channel"},
      {Check::schema, "a source", "which only the server sets"},
      {Check::open_close, "open changes a setting", "open or close sent SET 0"},
      {Check::read, "read fails", "read of every value failed"},
      {Check::read, "read throws", "read threw: lost the port"},
      {Check::read, "read throws an int", "not a std::exception"},
      {Check::read, "read misses a value", "returns no entry for it"},
      {Check::read, "read has the wrong type", "does not hold a value of its type"},
      {Check::read, "read has an unknown choice", "which it does not have"},
      {Check::read, "read is out of range", "outside its range"},
      {Check::read, "read of one gives all", "read of one id returns 3 entries"},
      {Check::write, "read fails", "before its write failed"},
      {Check::write, "write fails", "the write failed: no reply"},
      {Check::write, "not in changed", "level is not in changed"},
      {Check::write, "changed differs", "changed differs from the read-back"},
      {Check::write, "the sequence stays", "the settings sequence did not rise"},
      {Check::write, "the sequence moves", "the settings sequence moved"},
      {Check::write, "out of range applies", "the device does not limit it"},
      {Check::write, "coerced to no limit", "not to its nearest limit"},
      {Check::write, "out of range is rejected and sends", "sent SET 3, which is not read-only"},
      {Check::write, "a refused write applies", "is not rejected"},
      {Check::write, "a refused write sends", "sent a command for a refused write"},
      {Check::write, "applied to another value", "is applied, but holds another value than asked"},
      {Check::write, "coerced to what was asked", "is coerced, but holds what was asked"},
      {Check::random_writes, "applied to another value", "is applied, but holds another value than asked"},
      {Check::random_writes, "a write changes the schema silently", "the report does not say so"},
      {Check::random_writes, "acquire changes the schema silently", "in acquire without schema_changed"},
      {Check::random_writes, "a read-only write is taken", "is read-only, and its write is not rejected"},
      {Check::errors, "any action runs", "an unknown action runs"},
      {Check::acquire, "acquire fails", "acquire failed: no sweep"},
      {Check::acquire, "no frame", "no frame within the first-frame limit"},
      {Check::acquire, "frame of an unknown stream", "which the schema does not have"},
      {Check::acquire, "wrong channel", "the channels are not the stream's"},
      {Check::acquire, "short channel", "holds 1 values"},
      {Check::acquire, "wrong x unit", "has the wrong x unit"},
      {Check::acquire, "a setting missing from the frame", "the frame's provenance has no value of level"},
      {Check::acquire, "frame from the future", "newer than the device's settings"},
      {Check::acquire, "the frames stay at the first sequence", "no frame of the settings sequence"},
      {Check::acquire, "the frames keep an old value", "has another value of level than the device reads"},
      {Check::stop, "slow to stop", "idle ended acquire after"},
      {Check::stop, "deaf between frames", "acquire did not ask for a stop for"},
      {Check::stop, "go is not cancellable", "go is not cancellable"},
      {Check::stop, "go reports nothing", "reports no progress"},
      {Check::stop, "go ignores a cancel", "ended without cancellation"},
      {Check::random_writes, "changed differs", "the last report said"},
      {Check::random_writes, "the sequence stays", "the settings sequence did not rise"},
      {Check::random_writes, "read is out of range", "outside its range"},
      {Check::random_writes, "not in changed", "the last report said"},
  };
  for(auto const &one : broken) {
    auto const said = failures(fixture(one.fault), one.check);
    EXPECT_NE(said.find(one.message), std::string::npos) << one.fault << ": " << said;
  }
}

TEST(Conformance, AFixtureThatSkipsARuleFails) {
  auto target = fixture("");
  target.sent = nullptr;
  EXPECT_NE(failures(target, Check::open_close).find("has no call log"), std::string::npos);
  target = fixture("");
  target.open = nullptr;
  EXPECT_NE(failures(target, Check::read).find("has no open"), std::string::npos);
  target = fixture("");
  target.x_units.clear();
  EXPECT_NE(failures(target, Check::acquire).find("states no x unit"), std::string::npos);
  target = fixture("");
  target.cancel_action.reset();
  EXPECT_NE(failures(target, Check::stop).find("names no cancel_action"), std::string::npos);
  target.cancel_action = rfbench::conformance::CancelAction{.id = "stay", .arguments = {}};
  EXPECT_NE(failures(target, Check::stop).find("is not in the schema"), std::string::npos);
  target = fixture("");
  target.safe_writes = {{.id = "volume", .value = Value{1.0}, .out_of_range = std::nullopt, .doc = ""}};
  EXPECT_NE(failures(target, Check::write).find("which the schema does not have"), std::string::npos);
  target.safe_writes = {{.id = "level", .value = Value{1.0}, .out_of_range = std::nullopt, .doc = ""}};
  EXPECT_NE(failures(target, Check::write).find("the write changes nothing"), std::string::npos);
  target = fixture("");
  target.name = "another";
  EXPECT_NE(failures(target, Check::module_abi).find("names itself differently"), std::string::npos);
  target.module = RFBENCH_UT_MODULE_WRONG;
  EXPECT_NE(failures(target, Check::module_abi).find("does not load"), std::string::npos);
  target = fixture("");
  target.opt_outs = {{.check = Check::errors, .part = "", .reason = "never"}};
  EXPECT_NE(failures(target, Check::errors).find("take no opt-out"), std::string::npos);
}

} // namespace
