#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_parse.hpp"
#include "fsh_session.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

// In schema order; the hardware test reads them in one targeted read.
std::vector<Id> transducer_ids() {
  return {Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"}, Id{"correction.transducer[1].unit"},
          Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}};
}

Parameter const &parameter_of(Schema const &schema, std::string_view id) {
  for(Parameter const &parameter : schema.parameters) {
    if(parameter.id == id) {
      return parameter;
    }
  }
  ADD_FAILURE() << "the schema holds no " << id;
  static Parameter const fallback{};
  return fallback;
}

std::vector<std::string> ids_of(std::vector<FshTransducerFile> const &files, std::string_view extension) {
  std::vector<std::string> out;
  for(auto const &file : files) {
    if(file.extension == extension) {
      out.push_back(file.name + "." + std::string{file.extension});
    }
  }
  return out;
}

// The refresh's own re-read of the catalog is AnFshFullReadReReadsTheTransducerCatalog.
TEST(Fsh, AnFshTransducerCatalogIsReadAtOpen) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<std::string> const open_head{"*IDN?\n",
                                           "*OPT?\n",
                                           "*CLS\n",
                                           "INST?\n",
                                           settings_query_text,
                                           "SYST:POW:SOUR?\n",
                                           "SYST:POW:STAT?\n",
                                           "MMEM:CDIR?\n",
                                           "MMEM:CDIR '\\Public\\Transducers'\n",
                                           "MMEM:CAT?\n",
                                           "MMEM:CDIR '\\Public'\n",
                                           "CORR:TRAN1:SEL?\n",
                                           "CORR:TRAN2:SEL?\n",
                                           "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                           gps_state_query_text};
  auto const sent = session.log().writes_from(0);
  ASSERT_GE(sent.size(), open_head.size());
  EXPECT_TRUE(std::equal(open_head.begin(), open_head.end(), sent.begin())) << "the open sent its reads out of order";
  // 83 pritrd, 4 sectrd, 5 isotrd, from the recording's MMEM:CAT? reply.
  std::string const catalog_reply = [&] {
    auto const &entries = session.log().entries();
    for(std::size_t const index : std::views::iota(std::size_t{1}, entries.size())) {
      if(!entries[index].write && entries[index - 1].write && entries[index - 1].data == "MMEM:CAT?\n") {
        return entries[index].data;
      }
    }
    ADD_FAILURE() << "the open never read the catalog";
    return std::string{};
  }();
  auto const parsed_catalog = parse_fsh_transducer_catalog(catalog_reply);
  ASSERT_TRUE(parsed_catalog.has_value());
  auto const primaries = ids_of(parsed_catalog.value(), "pritrd");
  auto const secondaries = ids_of(parsed_catalog.value(), "sectrd");
  auto const check = [&](std::string_view number, std::vector<std::string> const &expected) {
    auto const choices = parameter_of(session.device().schema(), "correction.transducer[" + std::string{number} + "].select").choices;
    ASSERT_EQ(choices.size(), expected.size());
    EXPECT_NE(std::ranges::find(choices, expected[0], &Choice::id), choices.end()) << expected[0] << " is not a choice";
    EXPECT_EQ(std::ranges::find(choices, std::string{"FSH-Z38.sectrd"}, &Choice::id) == choices.end(), number == "1")
        << "the lists mix the extensions";
    for(auto const &choice : choices) {
      EXPECT_EQ(choice.id, choice.label + "." + (number == "1" ? "pritrd" : "sectrd")) << "the label is not the file name";
      EXPECT_TRUE(choice.id.ends_with("pritrd") == (number == "1")) << "the list holds the other extension: " << choice.id;
      EXPECT_TRUE(choice.id != "RFEX_Dummy.isotrd") << "the list holds an isotrd: " << choice.id;
    }
  };
  check("1", primaries);
  check("2", secondaries);
  auto const mark = session.log().size();
  auto const targeted = session.read(transducer_ids()); // the state queries only, no new catalog
  auto const targeted_sent = session.log().writes_from(mark);
  std::vector<std::string> const targeted_expected{"CORR:TRAN1:SEL?\n", "CORR:TRAN2:SEL?\n",
                                                   "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n"};
  EXPECT_EQ(targeted_sent, targeted_expected);
  EXPECT_TRUE(std::ranges::none_of(targeted_sent, [](std::string const &written) { return written.starts_with("MMEM"); }));
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(targeted, id), nullptr) << "the targeted read lacks " << id;
  }
}

// The recording drops HE200A-500-3000 from the refresh's MMEM:CAT? reply: the selection is matched against the catalog that
// read got.
TEST(Fsh, AnFshFullReadReReadsTheTransducerCatalog) {
  Session session{"AFshOpens.catalogchange"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  std::vector<std::string> const expected{"INST?\n",
                                          settings_query_text,
                                          "SYST:POW:SOUR?\n",
                                          "SYST:POW:STAT?\n",
                                          "MMEM:CDIR?\n",
                                          "MMEM:CDIR '\\Public\\Transducers'\n",
                                          "MMEM:CAT?\n",
                                          "MMEM:CDIR '\\Public'\n",
                                          "CORR:TRAN1:SEL?\n",
                                          "CORR:TRAN2:SEL?\n",
                                          "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                          gps_state_query_text};
  EXPECT_EQ(session.log().writes_from(mark), expected);
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(values, id), nullptr) << "the full read lacks " << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[1].select")), "HE200A-500-3000")
      << "the selection was matched against the catalog the open read, not the one the refresh read";
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[2].select")), "FSH-Z38.sectrd");
}

TEST(Fsh, AnFshOpensWithNothingSelectedSendsNoStateQueries) {
  Session session{"AFshOpens.notransducers"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  for(auto const &written : session.log().writes_from(0)) {
    EXPECT_TRUE(written.find("CORR:TRAN1:STAT") == std::string::npos && written.find("CORR:TRAN2:STAT") == std::string::npos &&
                written.find("CORR:TRAN1:UNIT") == std::string::npos && written.find("CORR:TRAN2:UNIT") == std::string::npos)
        << "a state query went out while nothing is selected: " << written;
  }
  auto const values = session.read();
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[1].state")));
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[2].state")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].unit")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].unit")));
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"correction.transducer[1].state"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected) << report.results[0].message;
  EXPECT_NE(report.results[0].message.find("no factor is selected"), std::string::npos) << report.results[0].message;
  EXPECT_EQ(session.log().size(), mark) << "the rejected write sent or read something";
}

// Without the catalog read before a selection.
std::vector<std::string> from_the_selection(std::vector<std::string> writes) {
  auto const selection = std::ranges::find_if(writes, [](std::string const &line) { return line.contains(":SEL '"); });
  writes.erase(writes.begin(), selection);
  return writes;
}

// In the hardware test's order.
TEST(Fsh, AFshSelectsATransducerFactorAndSwitchesItOn) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read(transducer_ids());
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[1].state"))) << "the found factors are selected but off";
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[2].state"))) << "the found factors are selected but off";
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].unit")), "DB");
  session.write(standard_write());
  auto const level = session.read({Id{"ref_level"}, Id{"unit.power"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(level, "ref_level")), -30.0);
  EXPECT_EQ(std::get<std::string>(*find(level, "unit.power")), "DBM");

  // The written file name reads back, and the schema does not change: the axis stands.
  auto const select_mark = session.log().size();
  auto const sel_report = session.write({{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(sel_report.results.size(), 1U);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(std::get<std::string>(sel_report.results[0].value), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(sel_report.schema_changed);
  std::vector<std::string> const select_expected{"CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n", "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n",
                                                 settings_query_text};
  EXPECT_EQ(from_the_selection(session.log().writes_from(select_mark)), select_expected);

  // The reverse of the plugin's command order: SEL before ON before UNIT:POW DUVM.
  auto const combo_mark = session.log().size();
  auto const combo = session.write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                                    {Id{"correction.transducer[1].state"}, Value{true}},
                                    {Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(combo.results.size(), 3U);
  for(auto const &result : combo.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(combo.changed, "ref_level")), 107.5);
  EXPECT_EQ(std::get<std::string>(*find(combo.changed, "unit.power")), "DUVM");
  auto const combo_sent = from_the_selection(session.log().writes_from(combo_mark));
  ASSERT_GE(combo_sent.size(), 5U);
  EXPECT_EQ(combo_sent[0], "CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n");
  EXPECT_EQ(combo_sent[1], "CORR:TRAN1 ON\n");
  EXPECT_EQ(combo_sent[2], "UNIT:POW DUVM\n");
  EXPECT_EQ(combo_sent[3], "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n");
  EXPECT_EQ(combo_sent[4], settings_query_text);
  auto const unit_after = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_after, "unit.power")), "DUVM") << "the factor moved the axis";
  auto const unit_choices = parameter_of(session.device().schema(), "unit.power").choices;
  ASSERT_EQ(unit_choices.size(), 3U);
  EXPECT_EQ(unit_choices[0].id, "DUVM");
  EXPECT_EQ(unit_choices[1].id, "V_M");
  EXPECT_EQ(unit_choices[2].id, "W_M2");
  auto const level_parameter = parameter_of(session.device().schema(), "ref_level");
  EXPECT_EQ(level_parameter.unit, "dBµV/m");
  EXPECT_TRUE(level_parameter.ranges.empty()) << "the field units have no range";

  // The channel's unit is dBµV/m and the provenance carries the six transducer ids.
  auto frame_sink = session.fresh_sink();
  frame_sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(frame_sink).has_value());
  auto const frames = frame_sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].channels[0].unit, "dBµV/m");
  for(auto const &id : transducer_ids()) {
    EXPECT_NE(find(frames[0].provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  auto const off_mark = session.log().size();
  auto const off = session.write({{Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(off.results.size(), 1U);
  EXPECT_EQ(off.results[0].outcome, Outcome::applied) << off.results[0].message;
  EXPECT_TRUE(off.schema_changed) << "turning the factor off reverts the axis to DBM — the instrument drops the correction";
  std::vector<std::string> const off_expected{"CORR:TRAN1 OFF\n", "CORR:TRAN1:STAT?\n", settings_query_text};
  EXPECT_EQ(session.log().writes_from(off_mark), off_expected);
  auto const five_choices = parameter_of(session.device().schema(), "unit.power").choices;
  EXPECT_EQ(five_choices.size(), 5U);
  EXPECT_EQ(std::get<std::string>(*find(off.changed, "unit.power")), "DBM");
  auto const unit_back = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_back, "unit.power")), "DBM") << "the factor off restores the axis";

  // The secondary FSH-Z38; the axis stays.
  auto const second_select = session.write({{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}}});
  ASSERT_EQ(second_select.results.size(), 1U);
  EXPECT_EQ(second_select.results[0].outcome, Outcome::applied) << second_select.results[0].message;
  EXPECT_EQ(std::get<std::string>(second_select.results[0].value), "FSH-Z38.sectrd");
  auto const second_on = session.write({{Id{"correction.transducer[2].state"}, Value{true}}});
  ASSERT_EQ(second_on.results.size(), 1U);
  EXPECT_EQ(second_on.results[0].outcome, Outcome::applied) << second_on.results[0].message;
  auto const unit_mid = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_mid, "unit.power")), "DBM") << "a dB secondary leaves the axis";
  auto const second_off = session.write({{Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(second_off.results.size(), 1U);
  EXPECT_EQ(second_off.results[0].outcome, Outcome::applied) << second_off.results[0].message;

  // As the session found them; the selection only when it is a catalog id.
  auto const restore1 = session.write(
      {{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}, {Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(restore1.results.size(), 2U);
  for(auto const &result : restore1.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const restore2 = session.write(
      {{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}}, {Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(restore2.results.size(), 2U);
  for(auto const &result : restore2.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const restore3 = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}, {Id{"ref_level"}, Value{-30.0}}});
  ASSERT_EQ(restore3.results.size(), 2U);
  for(auto const &result : restore3.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  // The two selections and states plus the axis (the settings query).
  std::vector<Id> restore_watch = transducer_ids();
  restore_watch.emplace_back("unit.power");
  restore_watch.emplace_back("ref_level");
  auto const restored = session.read(restore_watch);
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[1].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[2].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].unit")), "DB");
  EXPECT_EQ(std::get<std::string>(*find(restored, "unit.power")), "DBM");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "ref_level")), -30.0);
}

} // namespace
