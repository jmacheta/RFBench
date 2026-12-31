#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "hw_fsh_fixture.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"

namespace {

using namespace hw_fsh_test;

// Of 631 levels, in the frame's unit.
double trace_median(Frame const &frame) {
  auto levels = std::get<std::vector<float>>(frame.channels[0].data);
  std::ranges::sort(levels);
  return static_cast<double>(levels[levels.size() / 2]);
}

// A recording of the open must hold none of them.
constexpr std::array<std::string_view, 5> open_state_changes{"INIT:CONT", "FORM ", "FREQ:MODE", "TRIG:SOUR ", "SOUR:TG:POW"};

TEST_F(FshHardware, AFshReadsBackEverySetting) {
  open();
  write_ok(standard_write(), "standard");
  auto const real = [](char const *id, double value) { return Values{{Id{id}, Value{value}}}; };
  auto const flag = [](char const *id, bool value) { return Values{{Id{id}, Value{value}}}; };
  auto const text = [](char const *id, char const *value) { return Values{{Id{id}, Value{std::string{value}}}}; };
  struct Step {
    char const *what;
    Values changes;
  };
  std::vector<Step> steps{
      {"center", real("sweep.center", 433.5e6)},
      {"span", real("sweep.span", 4e6)},
      {"start", real("sweep.start", 433e6)},
      {"stop", real("sweep.stop", 435e6)},
      {"rbw 30 kHz", real("rbw", 30e3)},
      {"rbw 4 kHz", real("rbw", 4e3)},
      {"rbw.auto true", flag("rbw.auto", true)},
      {"rbw 100 kHz with rbw.auto on", real("rbw", 100e3)}, // a lone value's effect on its auto switch
      {"rbw.auto false", flag("rbw.auto", false)},
      {"vbw 10 kHz", real("vbw", 10e3)},
      {"vbw.auto true", flag("vbw.auto", true)},
      {"vbw.auto false", flag("vbw.auto", false)},
      {"ref_level -30", real("ref_level", -30)},
      {"offset 3", real("ref_level.offset", 3)},
      {"offset 0", real("ref_level.offset", 0)},
      {"attenuation 10", real("attenuation", 10)},
      {"attenuation 7", real("attenuation", 7)},
      {"attenuation.auto true", flag("attenuation.auto", true)},
      {"attenuation 10 with auto on", real("attenuation", 10)},
      {"attenuation.auto false", flag("attenuation.auto", false)},
      {"preamp true", flag("preamp", true)},
      {"attenuation 40 with preamp", real("attenuation", 40)},
      {"preamp false", flag("preamp", false)},
      {"sweep_time 0.0001", real("sweep_time", 0.0001)}, // the manual minimum
      {"sweep_time 0.001", real("sweep_time", 0.001)},
      {"sweep_time 0.01", real("sweep_time", 0.01)},
      {"sweep_time 0.5", real("sweep_time", 0.5)},
      {"sweep_time.auto true", flag("sweep_time.auto", true)},
  };
  for(char const *detector : {"auto_peak", "peak", "neg_peak", "sample", "rms"}) {
    steps.push_back({detector, text("detector", detector)});
  }
  for(char const *mode : {"clear_write", "max_hold", "min_hold", "average"}) {
    steps.push_back({"neg_peak before the trace mode", text("detector", "neg_peak")}); // does the trace mode change the detector
    steps.push_back({mode, text("trace[1].mode", mode)});
  }
  steps.push_back({"count 4", Values{{Id{"trace[1].average_count"}, Value{std::int64_t{4}}}}});
  steps.push_back({"continuous false", flag("continuous", false)});
  steps.push_back({"continuous true", flag("continuous", true)});
  steps.push_back({"mode analyzer", text("mode", "analyzer")});
  steps.push_back({"center 433.92 MHz, span 30 GHz", Values{{Id{"sweep.center"}, Value{433.92e6}}, {Id{"sweep.span"}, Value{30e9}}}});
  for(Step const &step : steps) {
    (void)write(step.changes, step.what);
  }
}

TEST_F(FshHardware, AFshWritesEverySettingInOneWrite) {
  open();
  auto const found = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  Values changes = standard_write();
  for(auto &[id, value] : changes) {
    if(id == "vbw.auto") { // the standard write has it true; this write sets it false with a vbw
      value = Value{false};
    }
  }
  changes.emplace_back(Id{"vbw"}, Value{10e3});
  changes.emplace_back(Id{"detector"}, Value{std::string{"rms"}});
  changes.emplace_back(Id{"ref_level.offset"}, Value{0.0});
  changes.emplace_back(Id{"unit.power"}, Value{std::string{"DBUV"}}); // the unit goes before the window and the level
  changes.emplace_back(Id{"mode"}, Value{std::string{"analyzer"}});
  changes.emplace_back(Id{"continuous"}, Value{true});
  // The plugin's order is fixed; the request is in the reverse of it.
  auto const rank = [](Id const &id) {
    static std::vector<std::string> const order{"mode",     "unit.power",       "sweep.center", "sweep.span",       "rbw.auto",
                                                "rbw",      "vbw.auto",         "vbw",          "trace[1].mode",    "trace[1].average_count",
                                                "detector", "ref_level.offset", "ref_level",    "attenuation.auto", "attenuation",
                                                "preamp",   "sweep_time.auto",  "continuous"};
    return std::ranges::find(order, id) - order.begin();
  };
  std::ranges::sort(changes, [&](auto const &first, auto const &second) { return rank(first.first) > rank(second.first); });
  auto const report = write(changes, "every setting");
  ASSERT_EQ(report.results.size(), changes.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, changes.size())) {
    EXPECT_EQ(report.results[index].id, changes[index].first);
    EXPECT_NE(report.results[index].outcome, Outcome::rejected) << report.results[index].id << ": " << report.results[index].message;
  }
  EXPECT_EQ(report.schema_changed, unit0 != "DBUV") << "the write changed the unit";
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{-30.0}}}, "restore the unit and the level");
  auto const back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(show(*find(*back, "unit.power")), unit0);
}

TEST_F(FshHardware, AFshWritesAndReadsBackTheDisplayRange) {
  open();
  auto const before = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(find(*before, "display.range"), nullptr);
  double const range0 = std::get<double>(*find(*before, "display.range"));
  restore_lines = {"DISP:TRAC:Y " + scpi_number(range0)};

  auto const report = write({{Id{"display.range"}, Value{50.0}}}, "display.range 50");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0); // field 21 of the read-back query
  EXPECT_EQ(report.settings_sequence, 1U);                           // the display range shapes no data

  auto const after = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "display.range")), 50.0);

  write_ok({{Id{"display.range"}, Value{range0}}}, "restore the display range");
  auto const back = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "display.range")), range0);
}

TEST_F(FshHardware, AFshKeepsTheRbwAndAttenuationAndTheOpenChangesNothing) {
  open();
  auto const found = device->read({Id{"rbw"}, Id{"rbw.auto"}, Id{"attenuation"}, Id{"attenuation.auto"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  restore_lines = {std::get<bool>(*find(*found, "rbw.auto")) ? std::string{"BAND:AUTO ON"}
                                                             : "BAND " + scpi_hz(std::get<double>(*find(*found, "rbw"))),
                   std::get<bool>(*find(*found, "attenuation.auto")) ? std::string{"INP:ATT:AUTO ON"}
                                                                     : "INP:ATT " + scpi_number(std::get<double>(*find(*found, "attenuation")))};
  write_ok({{Id{"rbw"}, Value{10e3}}, {Id{"attenuation"}, Value{15.0}}}, "RBW 10 kHz, attenuation 15 dB");

  device.reset(); // the instrument keeps its settings
  std::filesystem::path const recording = std::filesystem::temp_directory_path() / "fsh_open_recording.jsonl";
  std::filesystem::remove(recording);
  auto reopened = connect(false, FshOptions{}, std::nullopt, recording);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_NE(find(*after, "rbw"), nullptr);
  ASSERT_NE(find(*after, "attenuation"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "rbw")), 10e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "attenuation")), 15.0) << "the next open reset the attenuation";

  for(std::string const &sent : recording_tx(recording)) {
    for(std::string_view const forbidden : open_state_changes) {
      EXPECT_FALSE(sent.starts_with(forbidden)) << "the open sent a state-changing command: " << sent;
    }
  }
}

TEST_F(FshHardware, AFshWritesAndReadsBackTheLevelUnit) {
  open();
  write_ok(standard_write(), "standard");
  auto const found = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  ASSERT_NE(find(*found, "unit.power"), nullptr);
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  std::println("the unit found at the start: {}", unit0);
  restore_lines = {"UNIT:POW " + unit0};

  struct UnitCase {
    char const *scpi;
    char const *symbol;
  };
  std::vector<UnitCase> const cases{{"DBM", "dBm"}, {"DBUV", "dBµV"}, {"DBMV", "dBmV"}, {"V", "V"}, {"W", "W"}};
  // 0 dBm is 223.6 mV at 50 Ω, so dBµV = dBm + 106.99, dBmV = dBm + 46.99.
  auto const to_dbm = [](std::string_view scpi, double median) {
    if(scpi == "DBUV") {
      return median - 106.99;
    }
    if(scpi == "DBMV") {
      return median - 46.99;
    }
    if(scpi == "V") {
      return (20.0 * std::log10(median)) + 13.01;
    }
    return (10.0 * std::log10(median)) + 30.0; // W
  };
  double dbm_median = 0;
  for(UnitCase const &unit_case : cases) {
    bool const changes = std::string_view{unit_case.scpi} != unit0;
    auto const report = write({{Id{"unit.power"}, Value{std::string{unit_case.scpi}}}}, unit_case.scpi);
    ASSERT_EQ(report.results.size(), 1U);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
    EXPECT_EQ(show(report.results[0].value), unit_case.scpi);
    EXPECT_EQ(report.schema_changed, changes) << "a unit write to another unit is a schema change";
    if(changes) {
      EXPECT_NE(find(report.changed, "unit.power"), nullptr);
      ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level";
      std::println("{}: ref_level reads back {}", unit_case.scpi, show(*find(report.changed, "ref_level")));
    }
    for(Parameter const &parameter : device->schema().parameters) {
      if(parameter.tag == "spectrum.ref_level") {
        EXPECT_EQ(parameter.unit, unit_case.symbol) << "the schema's ref_level unit follows the selection";
      }
    }
    auto const frames = measure(1, 15s);
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames[0]->channels[0].unit, unit_case.symbol);
    EXPECT_EQ(show(*find(frames[0]->provenance, "unit.power")), unit_case.scpi);
    auto levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
    ASSERT_EQ(levels.size(), 631U);
    std::ranges::sort(levels);
    auto const median = static_cast<double>(levels[315]);
    std::println("{}: trace median {}", unit_case.scpi, std::to_string(median));
    if(std::string_view{unit_case.scpi} == "DBM") {
      dbm_median = median;
    } else {
      EXPECT_NEAR(to_dbm(unit_case.scpi, median), dbm_median, 3.0) << "the noise floor in " << unit_case.symbol << " is implausible";
    }
  }

  write_ok({{Id{"unit.power"}, Value{unit0}}}, "restore the unit");
  auto const back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(show(*find(*back, "unit.power")), unit0);
}

TEST_F(FshHardware, AFshSelectsAndSwitchesATransducerFactor) {
  open();
  // Through the targeted read: the state queries, no new catalog.
  auto const found = device->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"}, Id{"correction.transducer[1].unit"},
                                   Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}},
                                  progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  auto const text_of = [](Values const &values, char const *id) -> std::string {
    auto const *value = find(values, id);
    return value != nullptr && std::holds_alternative<std::string>(*value) ? std::get<std::string>(*value) : std::string{};
  };
  std::string const sel1_0 = text_of(found.value(), "correction.transducer[1].select");
  std::string const unit1_0 = text_of(found.value(), "correction.transducer[1].unit");
  std::string const sel2_0 = text_of(found.value(), "correction.transducer[2].select");
  std::string const unit2_0 = text_of(found.value(), "correction.transducer[2].unit");
  std::println("found: [1] {} state {} unit {}; [2] {} state {} unit {}", sel1_0, show(*find(found.value(), "correction.transducer[1].state")),
               unit1_0, sel2_0, show(*find(found.value(), "correction.transducer[2].state")), unit2_0);
  write_ok(standard_write(), "standard");
  auto const level = device->read({Id{"ref_level"}, Id{"unit.power"}}, progress);
  ASSERT_TRUE(level.has_value()) << level.error().message;
  double const rlev0 = std::get<double>(*find(level.value(), "ref_level"));
  std::string const unit0 = std::get<std::string>(*find(level.value(), "unit.power"));

  // HE200A-500-3000.pritrd when the catalog holds it, else the first DBVM one.
  auto const choices_of = [&](char const *id) {
    for(Parameter const &parameter : device->schema().parameters) {
      if(parameter.id == id) {
        return parameter.choices;
      }
    }
    return std::vector<Choice>{};
  };
  auto const primaries = choices_of("correction.transducer[1].select");
  std::string chosen;
  for(Choice const &choice : primaries) {
    if(choice.id == "HE200A-500-3000.pritrd") {
      chosen = choice.id;
      break;
    }
  }
  if(chosen.empty()) {
    for(Choice const &choice : primaries) { // the catalog carries no unit: select the candidates and read .unit
      auto const probe = write({{Id{"correction.transducer[1].select"}, Value{choice.id}}}, ("probe " + choice.id).c_str());
      if(probe.results.at(0).outcome == Outcome::rejected) {
        continue;
      }
      auto const unit = device->read({Id{"correction.transducer[1].unit"}}, progress);
      ASSERT_TRUE(unit.has_value()) << unit.error().message;
      if(text_of(unit.value(), "correction.transducer[1].unit") == "DBVM") {
        chosen = choice.id;
        break;
      }
    }
  }
  ASSERT_FALSE(chosen.empty()) << "no DBVM primary factor in the catalog";
  std::println("the chosen primary: {}", chosen);
  // A failed assertion must not leave a factor on.
  restore_lines = {"CORR:TRAN1 OFF", "CORR:TRAN2 OFF", "UNIT:POW " + unit0, "DISP:TRAC:Y:RLEV " + scpi_number(rlev0)};

  // The written file name reads back, and the schema does not change: the axis stands.
  auto const sel_report = write({{Id{"correction.transducer[1].select"}, Value{chosen}}}, "select");
  ASSERT_EQ(sel_report.results.size(), 1U);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(show(sel_report.results[0].value), chosen);
  EXPECT_FALSE(sel_report.schema_changed);

  // The reverse of the plugin's command order; DUVM is accepted only because the factor is on first.
  auto const combo = write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                            {Id{"correction.transducer[1].state"}, Value{true}},
                            {Id{"correction.transducer[1].select"}, Value{chosen}}},
                           "combined");
  ASSERT_EQ(combo.results.size(), 3U);
  for(auto const &result : combo.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level";
  std::println("ref_level after the factor: {}", show(*find(combo.changed, "ref_level")));
  auto const unit_after = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_after.has_value()) << unit_after.error().message;
  EXPECT_EQ(show(*find(unit_after.value(), "unit.power")), "DUVM");
  auto const frames = measure(1, 20s);
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->channels[0].unit, "dBµV/m") << "the frame comes in the transducer's unit";
  for(char const *id : {"correction.transducer[1].state", "correction.transducer[1].select", "correction.transducer[1].unit",
                        "correction.transducer[2].state", "correction.transducer[2].select", "correction.transducer[2].unit"}) {
    EXPECT_NE(find(frames[0]->provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "state off");
  auto const unit_back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_back.has_value()) << unit_back.error().message;
  EXPECT_EQ(show(*find(unit_back.value(), "unit.power")), unit0);

  // The secondary FSH-Z38; the axis stays.
  auto const secondaries = choices_of("correction.transducer[2].select");
  std::string secondary;
  for(Choice const &choice : secondaries) {
    if(choice.id == "FSH-Z38.sectrd") {
      secondary = choice.id;
      break;
    }
  }
  if(secondary.empty() && !secondaries.empty()) {
    secondary = secondaries.front().id;
  }
  ASSERT_FALSE(secondary.empty()) << "no secondary factor in the catalog";
  write_ok({{Id{"correction.transducer[2].select"}, Value{secondary}}}, "secondary select");
  write_ok({{Id{"correction.transducer[2].state"}, Value{true}}}, "secondary on");
  auto const unit_mid = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_mid.has_value()) << unit_mid.error().message;
  EXPECT_EQ(show(*find(unit_mid.value(), "unit.power")), unit0) << "a dB secondary leaves the axis";
  write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "secondary off");

  // A found selection that is no catalog id stays selected but off, and the test says so.
  auto const in_choices = [](std::vector<Choice> const &choices, std::string_view id) {
    return std::ranges::any_of(choices, [&](Choice const &choice) { return choice.id == id; });
  };
  if(!sel1_0.empty() && in_choices(primaries, sel1_0)) {
    write_ok({{Id{"correction.transducer[1].select"}, Value{sel1_0}}, {Id{"correction.transducer[1].state"}, Value{false}}},
             "restore the primary selection");
  } else {
    std::println("the primary selection found ({}) is not a catalog id; the factor {} stays selected and off — there is no deselect",
                 sel1_0.empty() ? "nothing" : sel1_0.c_str(), chosen);
    write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "the chosen factor off");
  }
  if(!sel2_0.empty() && in_choices(secondaries, sel2_0)) {
    write_ok({{Id{"correction.transducer[2].select"}, Value{sel2_0}}, {Id{"correction.transducer[2].state"}, Value{false}}},
             "restore the secondary selection");
  } else {
    std::println("the secondary selection found ({}) is not a catalog id; {} stays selected and off", sel2_0.empty() ? "nothing" : sel2_0.c_str(),
                 secondary);
    write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "the secondary off");
  }
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{rlev0}}}, "restore the unit and the level");
  auto const restored = device->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"},
                                      Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"}, Id{"unit.power"}, Id{"ref_level"}},
                                     progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  std::println("restored: [1] {} {}; [2] {} {}; unit {}; ref_level {}", show(*find(restored.value(), "correction.transducer[1].select")),
               show(*find(restored.value(), "correction.transducer[1].state")), show(*find(restored.value(), "correction.transducer[2].select")),
               show(*find(restored.value(), "correction.transducer[2].state")), show(*find(restored.value(), "unit.power")),
               show(*find(restored.value(), "ref_level")));
}

// 10 Hz is the smallest span the FSH accepts.
TEST_F(FshHardware, AFshCoercesAWindowWithStartAboveStop) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(*find(*before, "sweep.start"));
  double const stop0 = std::get<double>(*find(*before, "sweep.stop"));
  restore_lines = {"FREQ:STAR " + scpi_hz(start0), "FREQ:STOP " + scpi_hz(stop0)};

  auto const above = write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, "start above stop");
  ASSERT_EQ(above.results.size(), 1U);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6);
  auto const collapsed = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(collapsed.has_value()) << collapsed.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const below = write({{Id{"sweep.stop"}, Value{start0}}}, "stop below start");
  ASSERT_EQ(below.results.size(), 1U);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const low = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(low.has_value()) << low.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.stop")), start0);

  write_ok({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, "restore the window");
  auto const back = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.stop")), stop0);
}

TEST_F(FshHardware, AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference) {
  open(1h);
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const source0 = std::get<std::string>(*find(*found, "trigger.source"));
  std::string const slope0 = std::get<std::string>(*find(*found, "trigger.slope"));
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  std::string const reference0 = std::get<std::string>(*find(*found, "clock.source"));
  std::println("the four as found: source {} slope {} impedance {} reference {}", source0, slope0, show(*find(*found, "input_impedance")),
               reference0);
  // Also when one of the test's asserts fails before the restore ends.
  restore_lines = {"TRIG:SOUR " + scpi_name(source0), "TRIG:SLOP " + scpi_name(slope0), "INP:IMP " + scpi_number(impedance0),
                   "ROSC:SOUR " + scpi_name(reference0)};

  auto const other_source = source0 == "free_run" ? std::string{"external"} : std::string{"free_run"};
  auto const other_slope = slope0 == "rising" ? std::string{"falling"} : std::string{"rising"};
  auto const other_impedance = impedance0 == 50 ? 75.0 : 50.0;
  auto const other_reference = reference0 == "internal" ? std::string{"external"} : std::string{"internal"};
  auto const report = write({{Id{"clock.source"}, Value{other_reference}},
                             {Id{"trigger.slope"}, Value{other_slope}},
                             {Id{"trigger.source"}, Value{other_source}},
                             {Id{"input_impedance"}, Value{other_impedance}}},
                            "the four in the reverse of the command order");
  ASSERT_EQ(report.results.size(), 4U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(show(report.results[0].value), other_reference);
  EXPECT_EQ(show(report.results[1].value), other_slope);
  EXPECT_EQ(show(report.results[2].value), other_source);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[3].value), other_impedance);
  for(char const *id : {"trigger.source", "trigger.slope", "input_impedance", "clock.source"}) {
    EXPECT_NE(find(report.changed, id), nullptr) << "changed holds " << id;
  }
  std::println("[M] sequence after the combined write: {}", report.settings_sequence);

  auto const back = write({{Id{"trigger.source"}, Value{source0}},
                           {Id{"trigger.slope"}, Value{slope0}},
                           {Id{"input_impedance"}, Value{impedance0}},
                           {Id{"clock.source"}, Value{reference0}}},
                          "the four found back");
  ASSERT_EQ(back.results.size(), 4U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = device->read(wanted, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_EQ(show(*find(*read_back, "trigger.source")), source0);
  EXPECT_EQ(show(*find(*read_back, "trigger.slope")), slope0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "input_impedance")), impedance0);
  EXPECT_EQ(show(*find(*read_back, "clock.source")), reference0);
}

// The 75 Ω setting corrects the levels: the medians differ by more than 1 dB.
TEST_F(FshHardware, AFshWritesTheImpedanceAndTheLevelsFollow) {
  open();
  write_ok(standard_write(), "standard");
  auto const found = device->read({Id{"input_impedance"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  restore_lines = {"INP:IMP " + scpi_number(impedance0)};
  std::println("impedance as found: {}", show(*find(*found, "input_impedance")));
  write_ok({{Id{"input_impedance"}, Value{50.0}}}, "impedance 50");
  auto const frames50 = measure(1, 15s);
  ASSERT_EQ(frames50.size(), 1U);
  double const median50 = trace_median(*frames50[0]);
  std::println("median at 50 ohm: {:.2f} dBm", median50);
  auto const report = write({{Id{"input_impedance"}, Value{75.0}}}, "impedance 75");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 75.0);
  auto const frames75 = measure(1, 15s);
  ASSERT_EQ(frames75.size(), 1U);
  double const median75 = trace_median(*frames75[0]);
  std::println("median at 75 ohm: {:.2f} dBm (shift {:+.2f} dB)", median75, median75 - median50);
  EXPECT_GT(std::abs(median75 - median50), 1.0) << "the 75 ohm setting corrects the levels";
  auto const &provenance = frames75[0]->provenance;
  ASSERT_NE(find(provenance, "input_impedance"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 75.0);
  write_ok({{Id{"input_impedance"}, Value{impedance0}}}, "the impedance found back");
  auto const back = device->read({Id{"input_impedance"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "input_impedance")), impedance0);
}

TEST_F(FshHardware, AFshWritesAndReadsBackTheMinorSettings) {
  open(1h);
  std::vector<Id> const wanted{Id{"freq.offset"}, Id{"sweep.center_step"}, Id{"display.ref_position"}, Id{"display.scale"}, Id{"trigger.level"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const offset0 = std::get<double>(*find(*found, "freq.offset"));
  double const step0 = std::get<double>(*find(*found, "sweep.center_step"));
  double const position0 = std::get<double>(*find(*found, "display.ref_position"));
  std::string const scale0 = std::get<std::string>(*find(*found, "display.scale"));
  double const level0 = std::get<double>(*find(*found, "trigger.level"));
  std::println("the five as found: offset {} step {} position {} scale {} level {}", show(*find(*found, "freq.offset")),
               show(*find(*found, "sweep.center_step")), show(*find(*found, "display.ref_position")), scale0, show(*find(*found, "trigger.level")));
  restore_lines = {"FREQ:OFFS " + scpi_hz(offset0), "FREQ:CENT:STEP " + scpi_hz(step0), "DISP:TRAC:Y:RPOS " + scpi_number(position0),
                   "DISP:TRAC:Y:SPAC " + std::string{scale0 == "linear" ? "LIN" : "LOG"}, "TRIG:LEV:VID " + scpi_number(level0)};

  write_ok(standard_write(), "standard");

  // To a value that differs from the found one.
  auto const offset_report = write({{Id{"freq.offset"}, Value{1000.0}}}, "freq.offset 1000");
  ASSERT_EQ(offset_report.results.size(), 1U);
  EXPECT_EQ(offset_report.results[0].outcome, Outcome::applied) << offset_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(offset_report.results[0].value), 1000.0);
  EXPECT_NE(find(offset_report.changed, "freq.offset"), nullptr);
  // The window replies carry the offset while it is set.
  auto const window = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}}, progress);
  ASSERT_TRUE(window.has_value()) << window.error().message;
  std::println("the window while the offset is set: start {} stop {} center {}", show(*find(*window, "sweep.start")),
               show(*find(*window, "sweep.stop")), show(*find(*window, "sweep.center")));
  std::uint64_t const offset_sequence = offset_report.settings_sequence;

  auto const step_report = write({{Id{"sweep.center_step"}, Value{250000.0}}}, "sweep.center_step 250000");
  ASSERT_EQ(step_report.results.size(), 1U);
  EXPECT_EQ(step_report.results[0].outcome, Outcome::applied) << step_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(step_report.results[0].value), 250000.0);
  EXPECT_NE(find(step_report.changed, "sweep.center_step"), nullptr);
  EXPECT_EQ(step_report.settings_sequence, offset_sequence) << "the center step shapes no data";

  auto const position_report = write({{Id{"display.ref_position"}, Value{5.0}}}, "display.ref_position 5");
  ASSERT_EQ(position_report.results.size(), 1U);
  EXPECT_EQ(position_report.results[0].outcome, Outcome::applied) << position_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(position_report.results[0].value), 5.0); // the device rounds to whole numbers
  EXPECT_NE(find(position_report.changed, "display.ref_position"), nullptr);
  EXPECT_EQ(position_report.settings_sequence, offset_sequence);

  auto const scale_report = write({{Id{"display.scale"}, Value{std::string{"linear"}}}}, "display.scale linear");
  ASSERT_EQ(scale_report.results.size(), 1U);
  EXPECT_EQ(scale_report.results[0].outcome, Outcome::applied) << scale_report.results[0].message;
  EXPECT_EQ(show(scale_report.results[0].value), "linear");
  EXPECT_NE(find(scale_report.changed, "display.scale"), nullptr);
  EXPECT_EQ(scale_report.settings_sequence, offset_sequence);

  auto const level_report = write({{Id{"trigger.level"}, Value{30.0}}}, "trigger.level 30");
  ASSERT_EQ(level_report.results.size(), 1U);
  EXPECT_EQ(level_report.results[0].outcome, Outcome::applied) << level_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level_report.results[0].value), 30.0);
  EXPECT_NE(find(level_report.changed, "trigger.level"), nullptr);
  EXPECT_EQ(level_report.settings_sequence, offset_sequence + 1) << "the trigger level is shapes_data";

  // In the reverse of the plugin's command order.
  auto const combined = write({{Id{"trigger.level"}, Value{40.0}},
                               {Id{"display.ref_position"}, Value{6.0}},
                               {Id{"display.scale"}, Value{std::string{"log"}}},
                               {Id{"sweep.center_step"}, Value{500000.0}},
                               {Id{"freq.offset"}, Value{2000.0}}},
                              "the five in the reverse of the command order");
  ASSERT_EQ(combined.results.size(), 5U);
  for(auto const &result : combined.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(combined.settings_sequence, level_report.settings_sequence + 1);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[0].value), 40.0);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[1].value), 6.0);
  EXPECT_EQ(show(combined.results[2].value), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[3].value), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[4].value), 2000.0);
  for(char const *id : {"trigger.level", "display.ref_position", "display.scale", "sweep.center_step", "freq.offset"}) {
    EXPECT_NE(find(combined.changed, id), nullptr) << "changed holds " << id;
  }

  // Rejected with the queue messages, the values kept.
  auto const too_far = write({{Id{"freq.offset"}, Value{200e9}}}, "freq.offset 200 GHz");
  ASSERT_EQ(too_far.results.size(), 1U);
  EXPECT_EQ(too_far.results[0].outcome, Outcome::rejected);
  std::println("freq.offset 200 GHz: {}", too_far.results[0].message);
  auto const level_high = write({{Id{"trigger.level"}, Value{150.0}}}, "trigger.level 150");
  ASSERT_EQ(level_high.results.size(), 1U);
  EXPECT_EQ(level_high.results[0].outcome, Outcome::rejected);
  std::println("trigger.level 150: {}", level_high.results[0].message);
  auto const step_low = write({{Id{"sweep.center_step"}, Value{0.5}}}, "sweep.center_step 0.5");
  ASSERT_EQ(step_low.results.size(), 1U);
  EXPECT_EQ(step_low.results[0].outcome, Outcome::rejected);
  std::println("sweep.center_step 0.5: {}", step_low.results[0].message);
  auto const position_high = write({{Id{"display.ref_position"}, Value{11.0}}}, "display.ref_position 11");
  ASSERT_EQ(position_high.results.size(), 1U);
  EXPECT_EQ(position_high.results[0].outcome, Outcome::rejected);
  std::println("display.ref_position 11: {}", position_high.results[0].message);
  auto const kept = device->read(wanted, progress);
  ASSERT_TRUE(kept.has_value()) << kept.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "freq.offset")), 2000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "sweep.center_step")), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "display.ref_position")), 6.0);
  EXPECT_EQ(show(*find(*kept, "display.scale")), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "trigger.level")), 40.0);

  auto const back = write({{Id{"freq.offset"}, Value{offset0}},
                           {Id{"sweep.center_step"}, Value{step0}},
                           {Id{"display.ref_position"}, Value{position0}},
                           {Id{"display.scale"}, Value{scale0}},
                           {Id{"trigger.level"}, Value{level0}}},
                          "the five found back");
  ASSERT_EQ(back.results.size(), 5U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = device->read(wanted, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "freq.offset")), offset0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "sweep.center_step")), step0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "display.ref_position")), position0);
  EXPECT_EQ(show(*find(*read_back, "display.scale")), scale0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "trigger.level")), level0);
}

} // namespace
