#include <algorithm>
#include <chrono>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_session.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

// The queries are scripted, the rest is recorded.
TEST(Fsh, AnFshMarkerActionPutsAMarkerThatWasOnBackWhereItStood) {
  auto state = fake_state();
  std::string const save{marker_save_query_text_for_fake};
  state->answers[save] = "1;0;0;0;3\n";
  state->answers["CALC:MARK1:X?"] = "100500000\n";
  state->answers["CALC:MARK1:FUNC:NOIS:RES?"] = "-120\n";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto sink = session.fresh_sink();
  auto const mark = session.log().size();
  auto const done = session.device().run("noise_marker", {{Id{"frequency"}, Value{session.read({Id{"sweep.center"}}).at(0).second}}}, sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const writes = session.log().writes_from(mark);
  auto const restored = std::ranges::find(writes, std::string{"CALC:MARK1 ON\n"});
  auto const placed = std::ranges::find(writes, std::string{"CALC:MARK1:X 100500000.000\n"});
  EXPECT_NE(restored, writes.end());
  EXPECT_NE(placed, writes.end()) << "the marker stayed at the action's frequency";
}

// The five marker values in one round trip, and the four result queries.
constexpr char const *marker_save_query_text =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?\n";

// An unknown action, a missing or no finite `frequency`, a missing `db`, and zero span.
TEST(Fsh, AnFshMarkerActionRefusesWhatItCannotRun) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const unknown = session.device().run("peak_search", {}, session.sink());
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
  EXPECT_EQ(unknown.error().id, "peak_search");
  auto const missing = session.device().run("noise_marker", {}, session.sink());
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, Code::invalid_argument);
  EXPECT_NE(missing.error().message.find("frequency"), std::string::npos) << missing.error().message;
  auto const not_finite =
      session.device().run("frequency_counter", {{Id{"frequency"}, Value{std::numeric_limits<double>::quiet_NaN()}}}, session.sink());
  ASSERT_FALSE(not_finite.has_value());
  EXPECT_EQ(not_finite.error().code, Code::invalid_argument);
  EXPECT_NE(not_finite.error().message.find("frequency"), std::string::npos) << not_finite.error().message;
  auto const missing_db = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_FALSE(missing_db.has_value());
  EXPECT_EQ(missing_db.error().code, Code::invalid_argument);
  EXPECT_NE(missing_db.error().message.find("db"), std::string::npos) << missing_db.error().message;
  EXPECT_EQ(session.log().writes_from(mark), std::vector<std::string>{}) << "the refused runs sent nothing";
  // The recording's session runs to its span-0 write.
  session.write(standard_write());
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  auto const ndb = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}, {Id{"db"}, Value{6.0}}}, session.sink());
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  session.write({{Id{"sweep.span"}, Value{0.0}}});
  auto const refused_mark = session.log().size();
  auto const refused = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::invalid_argument);
  EXPECT_NE(refused.error().message.find("the marker actions need a frequency window"), std::string::npos) << refused.error().message;
  EXPECT_EQ(session.log().writes_from(refused_mark), std::vector<std::string>{}) << "the refusal sent nothing";
  session.write({{Id{"sweep.span"}, Value{2e6}}});
}

// In the hardware test's order.
TEST(Fsh, AnFshRunsTheFrequencyCounterAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const mark = session.log().size();
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  ASSERT_NE(find(*counter, "frequency"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*counter, "frequency")) || std::holds_alternative<double>(*find(*counter, "frequency")));
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 12U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:COUN ON\n");
  EXPECT_EQ(writes[4], "INIT:CONT OFF\n") << "the continuous copy was true";
  EXPECT_EQ(writes[5], "*CLS;:INIT;*OPC\n");
  auto const count_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:COUN:FREQ?\n"}) - writes.begin());
  EXPECT_GT(count_at, 6U) << "the polls run before the count query";
  for(std::size_t const index : std::views::iota(std::size_t{6}, count_at)) {
    EXPECT_EQ(writes[index], "*ESR?\n") << "only the polls between the INIT and the count query";
  }
  // The N dB distance goes before its state, as at the switch-on.
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(writes[writes.size() - 2], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  std::vector<std::string> const restore{"CALC:MARK1 OFF\n", "CALC:MARK1:COUN OFF\n", "CALC:MARK1:FUNC:NOIS OFF\n", "CALC:MARK1:FUNC:NDBD 3\n",
                                         "CALC:MARK1:FUNC:NDBD:STAT OFF\n"};
  for(std::size_t const offset : std::views::iota(std::size_t{0}, restore.size())) {
    EXPECT_EQ(writes[writes.size() - 6 + offset], restore[offset]) << "the restore writes";
  }
  // The recording's answers pin how many go.
  EXPECT_GE(session.log().count_writes("CALC:MARK1:COUN:FREQ?\n", "", mark), 1);
}

// The density is in the level unit per Hz.
TEST(Fsh, AnFshRunsTheNoiseMarkerAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto const mark = session.log().size();
  auto noise_sink = session.fresh_sink();
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, noise_sink);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  ASSERT_NE(find(*noise, "noise"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*noise, "noise")) || std::holds_alternative<double>(*find(*noise, "noise")));
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 11U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:FUNC:NOIS ON\n");
  EXPECT_EQ(writes[4], "INIT:CONT OFF\n");
  EXPECT_EQ(writes[5], "*CLS;:INIT;*OPC\n");
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(session.log().count_writes("CALC:MARK1:FUNC:NOIS:RES?\n", "", mark), 1) << "one result query";
  auto const schema = session.device().schema();
  auto const result_unit = std::ranges::find_if(schema.actions, [](auto const &action) { return action.id == "noise_marker"; });
  ASSERT_NE(result_unit, schema.actions.end());
  ASSERT_EQ(result_unit->results.size(), 1U);
  EXPECT_EQ(result_unit->results[0].unit, "dBm/Hz");
}

// The two crossings come from FREQ? and the bandwidth from RES?; a sentinel is no value.
TEST(Fsh, AnFshRunsTheNdbDownAction) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto counter_sink = session.fresh_sink();
  auto const counter = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, counter_sink);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  auto noise_sink = session.fresh_sink();
  auto const noise = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, noise_sink);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  auto const mark = session.log().size();
  auto ndb_sink = session.fresh_sink();
  auto const ndb = session.device().run("ndb_down", {{Id{"frequency"}, Value{433.92e6}}, {Id{"db"}, Value{6.0}}}, ndb_sink);
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  for(char const *id : {"left_frequency", "right_frequency", "bandwidth"}) {
    ASSERT_NE(find(*ndb, id), nullptr) << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*ndb, id)) || std::holds_alternative<double>(*find(*ndb, id))) << id;
  }
  auto const writes = session.log().writes_from(mark);
  ASSERT_GE(writes.size(), 12U);
  EXPECT_EQ(writes[0], marker_save_query_text);
  EXPECT_EQ(writes[1], "CALC:MARK1 ON\n");
  EXPECT_EQ(writes[2], "CALC:MARK1:X 433920000.000\n");
  EXPECT_EQ(writes[3], "CALC:MARK1:FUNC:NDBD 6\n") << "the distance write alone leaves the state at 0";
  EXPECT_EQ(writes[4], "CALC:MARK1:FUNC:NDBD:STAT ON\n");
  EXPECT_EQ(writes[5], "INIT:CONT OFF\n");
  EXPECT_EQ(writes[6], "*CLS;:INIT;*OPC\n");
  auto const freq_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:FUNC:NDBD:FREQ?\n"}) - writes.begin());
  auto const res_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"CALC:MARK1:FUNC:NDBD:RES?\n"}) - writes.begin());
  EXPECT_GT(freq_at, 7U) << "the polls run before the result queries";
  EXPECT_EQ(res_at, freq_at + 1) << "the bandwidth query follows the crossings";
  EXPECT_EQ(writes.back(), "INIT:CONT ON\n");
  EXPECT_EQ(writes[writes.size() - 2], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  EXPECT_EQ(writes[writes.size() - 3], "CALC:MARK1:FUNC:NDBD 3\n") << "the found distance goes back before the state";
}

// At the first stop check after the action's first *ESR?.
TEST(Fsh, AnFshMarkerActionCancelledDuringItsSweepAbortsAndRestores) {
  Session session{"AFshReadsTheDeviceMarkerResults"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 1, StopReason::cancel, "*CLS;:INIT;*OPC\n");
  auto const mark = session.log().size();
  auto const begin = std::chrono::steady_clock::now();
  auto const cancelled = session.device().run("frequency_counter", {{Id{"frequency"}, Value{433.92e6}}}, sink);
  auto const took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
  ASSERT_FALSE(cancelled.has_value());
  EXPECT_EQ(cancelled.error().code, Code::cancelled);
  EXPECT_LT(took, 5.0) << "the call ends with the cancel, not with the sweep's limit";
  auto const writes = session.log().writes_from(mark);
  ASSERT_FALSE(writes.empty());
  auto const abort_at = static_cast<std::size_t>(std::ranges::find(writes, std::string{"ABOR\n"}) - writes.begin());
  ASSERT_LT(abort_at, writes.size()) << "the ABOR ends the sweep";
  EXPECT_EQ(writes.size() - abort_at, 7U) << "after the ABOR the restore writes alone, no result query";
  EXPECT_EQ(writes[abort_at], "ABOR\n");
  EXPECT_EQ(writes[abort_at + 1], "CALC:MARK1 OFF\n");
  EXPECT_EQ(writes[abort_at + 2], "CALC:MARK1:COUN OFF\n");
  EXPECT_EQ(writes[abort_at + 3], "CALC:MARK1:FUNC:NOIS OFF\n");
  EXPECT_EQ(writes[abort_at + 4], "CALC:MARK1:FUNC:NDBD 3\n");
  EXPECT_EQ(writes[abort_at + 5], "CALC:MARK1:FUNC:NDBD:STAT OFF\n");
  EXPECT_EQ(writes[abort_at + 6], "INIT:CONT ON\n") << "the restore ends with the sweep state";
  EXPECT_EQ(session.log().count_writes("ABOR\n", "", mark), 1);
  auto device = session.take();
  device.reset(); // no pending measurement, no REAL,32, no sweep state of its own
  EXPECT_EQ(session.log().count_writes("ABOR\n", "", mark), 1);
}

} // namespace
