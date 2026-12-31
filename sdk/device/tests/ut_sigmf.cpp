#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/device/sigmf.hpp"
#include "rfbench/test_support/recording_dir.hpp"

namespace {

using namespace rfbench::device;

// "" when it is not.
std::string why_refused(std::string const &global, std::string const &captures = "[]") {
  auto const parsed = parse_sigmf_meta(R"({"global":)" + global + R"(,"captures":)" + captures + "}");
  return parsed.has_value() ? std::string{} : parsed.error().message;
}

char const *const good_global = R"({"core:datatype":"cf32_le","core:sample_rate":1000})";

TEST(Sigmf, RefusesTheGlobalFieldsItCannotPlayAndSaysWhy) {
  EXPECT_EQ(why_refused(good_global), "");
  std::vector<std::pair<std::string, std::string>> const refusals{
      {R"({"core:datatype":"rf32_le","core:sample_rate":1})", "rf32_le is not supported"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":0})", "num_channels"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":33})", "num_channels"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":"2"})", "num_channels"},
      {R"({"core:datatype":"cf32_le"})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":-1})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1e-300})", "sample_rate"},
      {R"({"core:datatype":"cf32_le","core:sample_rate":1,"core:dataset":"a.bin"})", "core:dataset"}};
  for(auto const &[global, reason] : refusals) {
    EXPECT_NE(why_refused(global).find(reason), std::string::npos) << global << ": " << why_refused(global);
  }
}

TEST(Sigmf, RefusesTheCapturesItCannotPlayAndWhatIsNoMetadata) {
  std::vector<std::pair<std::string, std::string>> const refusals{{R"([{"core:sample_start":0,"core:header_bytes":4}])", "header_bytes"},
                                                                  {R"([{"core:sample_start":9},{"core:sample_start":3}])", "order"},
                                                                  {R"([{"core:sample_start":-1}])", "sample index"},
                                                                  {R"([7])", "not an object"},
                                                                  {R"([{"core:sample_start":0,"rfbench:sample_rate":-1}])", "sample rate"}};
  for(auto const &[captures, reason] : refusals) {
    EXPECT_NE(why_refused(good_global, captures).find(reason), std::string::npos) << captures;
  }
  constexpr std::size_t far_too_deep = 100000;
  for(auto const &text : {std::string{"{"}, std::string{"[1]"}, std::string(far_too_deep, '[')}) {
    EXPECT_FALSE(parse_sigmf_meta(text).has_value()) << text.substr(0, 8);
  }
}

TEST(Sigmf, SamplesBeforeTheFirstCaptureKeepTheTimeOfTheRest) {
  auto const meta =
      parse_sigmf_meta(R"({"global":)" + std::string{good_global} + R"(,"captures":[{"core:sample_start":100},{"core:sample_start":200}]})");
  ASSERT_TRUE(meta.has_value());
  EXPECT_EQ(meta->captures.at(0).sample_start, 0U);
  EXPECT_EQ(meta->captures.at(0).global_index, 0U);
  EXPECT_EQ(meta->captures.at(1).global_index, 200U);
}

TEST(Sigmf, ALargeGlobalIndexIsTakenOffSoThatXStartsAtZero) {
  auto const meta =
      parse_sigmf_meta(R"({"global":)" + std::string{good_global} + R"(,"captures":[{"core:sample_start":0,"core:global_index":4248000000000000},)" +
                       R"({"core:sample_start":100,"core:global_index":4248000000000300}]})");
  ASSERT_TRUE(meta.has_value());
  EXPECT_EQ(meta->captures.at(0).global_index, 0U);
  EXPECT_EQ(meta->captures.at(1).global_index, 300U);
  EXPECT_TRUE(meta->captures.at(1).gap);
}

TEST(Sigmf, ANameStaysInItsDirectory) {
  EXPECT_TRUE(is_safe_file_name("sim-1_20260101-120000"));
  EXPECT_TRUE(is_safe_file_name("my capture (2)"));
  for(char const *name : {"", ".", "..", "../x", "a/b", "a\\b", "C:x", "a\nb", ".hidden", "\xff", "a\"b"}) {
    EXPECT_FALSE(is_safe_file_name(name)) << name;
  }
  EXPECT_EQ(recording_address("a?b=1&c%"), "file:a%3Fb%3D1%26c%25");
  EXPECT_EQ(parse_address(recording_address("a?b=1&c%"))->locator, "a?b=1&c%");
}

TEST(Sigmf, TheListTakesUtf8NamesAndPassesOverOthers) {
  RecordingDir const dir;
  std::string const name = "\xC5\xBC\xC3\xB3\xC5\x82_1";
  for(auto const extension : {sigmf_meta_extension, sigmf_data_extension}) {
    std::ofstream{recording_path(dir.path, name, extension), std::ios::binary} << R"({"global":{"core:datatype":"cu8","core:sample_rate":1000}})";
  }
#ifndef _WIN32 // a name there is UTF-16 and always converts
  std::ofstream{dir.path / "\xff.sigmf-meta"} << "{}";
#endif
  EXPECT_EQ(list_recordings(dir.path), std::vector{name});
  EXPECT_TRUE(read_recording(dir.path, name).has_value());
}

TEST(Sigmf, ADataFileOfTheWrongLengthForItsChannelsIsRefusedUnlessTheRecordingWasCutOff) {
  RecordingDir const dir;
  std::string const data(168, '\0'); // 10 instants of two cf32 channels and half of one more
  dir.write("two", R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":2}})", data);
  auto const refused = read_recording(dir.path, "two");
  ASSERT_FALSE(refused.has_value());
  EXPECT_NE(refused.error().message.find("whole samples of 2 channels"), std::string::npos);
  dir.write("cut", R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1,"core:num_channels":2,"rfbench:complete":false}})", data);
  auto const cut = read_recording(dir.path, "cut");
  ASSERT_TRUE(cut.has_value());
  EXPECT_EQ(cut->samples, 10U);
}

TEST(Sigmf, TheMetadataReadsWholeWhileItIsReplaced) {
  RecordingDir const dir;
  std::string const small = R"({"global":{"core:datatype":"cf32_le","core:sample_rate":1000}})";
  dir.write("r", small, "");
  auto const meta = recording_path(dir.path, "r", sigmf_meta_extension);
  std::jthread const writer{[&](std::stop_token const &stop) {
    for(int turn = 0; !stop.stop_requested(); ++turn) {
      auto const next = std::filesystem::path{meta} += ".next";
      std::ofstream{next, std::ios::binary} << std::string(turn % 2 == 0 ? 0 : 100000, ' ') << small;
      std::error_code busy; // Windows refuses the rename while the reader holds the file
      std::filesystem::rename(next, meta, busy);
    }
  }};
  for(int turn = 0; turn < 500; ++turn) {
    auto const found = read_recording(dir.path, "r");
    ASSERT_TRUE(found.has_value() || !found.error().message.contains("SigMF JSON")) << found.error().message;
    if(found.has_value()) {
      ASSERT_TRUE(found->bytes == small.size() || found->bytes == small.size() + 100000) << found->bytes;
    }
  }
}

} // namespace
