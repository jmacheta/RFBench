#include "iq_job.hpp"
#include "manager_test.hpp"
#include "measure_json.hpp"
#include "rfbench/conformance/golden.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "server_internal.hpp"
#include "ut_server.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace {

using namespace server_test;

// The tone at 100.1 MHz, 0 dBFS, over a center of 100 MHz.
class IqServer : public SimAnalyzer {
protected:
  void SetUp() override {
    SimAnalyzer::SetUp();
    client = hello();
    device = open_device(client, "sim:analyzer?speed=1000");
    ASSERT_TRUE(ask(client, "device.write",
                    {{"changes", nlohmann::json::array({nlohmann::json::array({"mode", "iq"}), nlohmann::json::array({"tone.frequency", 100.1e6}),
                                                        nlohmann::json::array({"tone.level", 0})})}})
                    .contains("result"));
  }

  nlohmann::json ask(ClientId const &who, std::string const &method, nlohmann::json params) { return call(method, std::move(params), who); }

  void watch_spectrum(ClientId const &who) { ASSERT_TRUE(ask(who, "device.watch", {{"streams", {{"rx.spectrum", "latest"}}}}).contains("result")); }

  std::shared_ptr<std::string const> spectrum(ClientId const &who, std::function<bool(nlohmann::json const &)> const &wanted) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto message = next_message(*manager, who, std::chrono::milliseconds(200));
      if(message && message->frame != nullptr) {
        auto const header = frame_header(message->frame);
        EXPECT_EQ(header["stream"], "rx.spectrum") << "a client that wants the spectrum gets no IQ";
        if(wanted(header)) {
          return message->frame;
        }
      }
    }
    return nullptr;
  }
};

TEST_F(IqServer, AViewsZeroSpanBandwidthAndFiltersAreTaken) {
  nlohmann::json const view{{"span", 0}, {"bandwidth", 0}, {"low_pass", 0}, {"high_pass", 0}, {"deemphasis", 0}, {"demod", "fm"}};
  EXPECT_TRUE(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", view}}).contains("result"));
}

TEST_F(IqServer, TheViewsOfTheSimsIqStreamReachTheClientWithItsSettingsAndItsMarker) {
  nlohmann::json const view{{"span", 1e-3}, {"offset", 100e3}};
  ASSERT_TRUE(ask(client, "measure.set",
                  {{"stream", "rx.time"}, {"iq_view", view}, {"markers", {{{"id", "M1"}, {"kind", "peak"}, {"channel", "amplitude"}}}}})
                  .contains("result"));
  ASSERT_TRUE(ask(client, "measure.set", {{"stream", "rx.constellation"}, {"iq_view", view}}).contains("result"));
  ASSERT_TRUE(ask(client, "device.watch", {{"streams", {{"rx.time", "latest"}, {"rx.constellation", "latest"}}}}).contains("result"));
  std::map<std::string, nlohmann::json> headers;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(headers.size() < 2 && std::chrono::steady_clock::now() < end) {
    auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
    if(message && message->frame != nullptr) {
      auto header = frame_header(message->frame);
      headers[header["stream"].get<std::string>()] = header;
    }
  }
  ASSERT_EQ(headers.size(), 2U);
  auto const &time = headers["rx.time"];
  EXPECT_EQ(time["x"]["unit"], "s");
  EXPECT_EQ(time["x"]["count"], 1000); // 1 ms at 1 MS/s
  EXPECT_EQ(time["channels"].size(), 6U);
  EXPECT_DOUBLE_EQ(time["provenance"]["iqv.offset"].get<double>(), 100e3);
  EXPECT_DOUBLE_EQ(time["info"]["iqv.bandwidth_max"].get<double>(), 800e3);
  EXPECT_NEAR(time["measure"]["markers"][0]["y"].get<double>(), 1.0, 0.01);
  EXPECT_EQ(headers["rx.constellation"]["channels"][0]["complex"], true);
}

TEST_F(IqServer, TheCcdfsLevelsReachTheClient) {
  ASSERT_TRUE(ask(client, "device.watch", {{"streams", {{"rx.ccdf", "latest"}}}}).contains("result"));
  nlohmann::json header;
  auto const end = std::chrono::steady_clock::now() + limit;
  while(header.is_null() && std::chrono::steady_clock::now() < end) {
    auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
    if(message && message->frame != nullptr) {
      header = frame_header(message->frame);
    }
  }
  ASSERT_FALSE(header.is_null());
  auto const &info = header["info"];
  // of a tone every sample is at the average
  for(char const *const id : {"ccdf.level_10", "ccdf.level_1", "ccdf.level_0.1"}) {
    ASSERT_TRUE(info.contains(id)) << info.dump();
    EXPECT_NEAR(info[id].get<double>(), 0, 0.1) << id;
  }
}

TEST_F(IqServer, TheDemodulationOfTheSimsModulatedToneReadsItsSettings) {
  struct Case {
    char const *demod;
    char const *setting;
    double value;
    char const *unit;
    double tolerance;
  };
  // the sim's rate of every modulation is 1 kHz; the AM depth is read against the mean envelope
  for(auto const &one : {Case{.demod = "am", .setting = "tone.am.depth", .value = 30, .unit = "%", .tolerance = 0.2},
                         Case{.demod = "fm", .setting = "tone.fm.deviation", .value = 5000, .unit = "Hz", .tolerance = 20},
                         Case{.demod = "pm", .setting = "tone.pm.deviation", .value = 1, .unit = "rad", .tolerance = 0.01}}) {
    auto const write = [&](char const *id, nlohmann::json value) {
      ASSERT_TRUE(
          ask(client, "device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({id, std::move(value)})})}}).contains("result"));
    };
    write("tone.modulation", one.demod);
    write(one.setting, one.value);
    nlohmann::json const view{{"span", 10e-3}, {"offset", 100e3}, {"bandwidth", 40e3}, {"demod", one.demod}};
    ASSERT_TRUE(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", view}}).contains("result"));
    ASSERT_TRUE(ask(client, "device.watch", {{"streams", {{"rx.demod", "latest"}}}}).contains("result"));
    nlohmann::json info;
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const message = next_message(*manager, client, std::chrono::milliseconds(200));
      if(message && message->frame != nullptr) {
        auto const header = frame_header(message->frame);
        // frames of the settings before may still arrive
        if(header["provenance"]["iqv.demod"] == one.demod && header["channels"][0]["unit"] == one.unit && header["info"].contains("demod.rate") &&
           std::abs(header["info"]["demod.half_peak"].get<double>() - one.value) < one.tolerance) {
          info = header["info"];
          break;
        }
      }
    }
    ASSERT_FALSE(info.is_null()) << one.demod;
    EXPECT_NEAR(info["demod.rate"].get<double>(), 1000, 1) << one.demod;
    EXPECT_NEAR(info["demod.carrier_error"].get<double>(), 0, 2) << one.demod;
  }
}

TEST_F(IqServer, ADemodulationThatIsNoneIsRefused) {
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"demod", "usb"}}}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"deemphasis", 1e-6}}}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.demod"}, {"iq_view", {{"low_pass", -1}}}})["error"]["code"], "bad_request");
}

TEST_F(IqServer, TheSettingsOfOneComputedStreamAreRefusedOnTheOther) {
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.time"}, {"spectrum", nlohmann::json::object()}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"iq_view", nlohmann::json::object()}})["error"]["code"], "bad_request");
  EXPECT_EQ(ask(client, "measure.set", {{"stream", "rx.time"}, {"iq_view", {{"span", -1}}}})["error"]["code"], "bad_request");
}

TEST_F(IqServer, TheSpectrumOfTheSimsIqStreamReachesTheClientWithoutTheSamples) {
  ASSERT_TRUE(
      ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"window", "flat_top"}}}, {"markers", {{{"id", "M1"}, {"kind", "peak"}}}}})
          .contains("result"));
  watch_spectrum(client);
  auto const frame = spectrum(client, [](auto const &header) { return header["channels"][0]["unit"] == "dBFS"; });
  ASSERT_NE(frame, nullptr);
  auto const header = frame_header(frame);
  EXPECT_EQ(header["x"]["unit"], "Hz");
  EXPECT_DOUBLE_EQ(header["x"]["start"].get<double>(), 99.5e6);
  EXPECT_EQ(header["x"]["count"], 4096);
  EXPECT_EQ(header["provenance"]["fft.window"], "flat_top");
  auto const marker = header["measure"]["markers"][0];
  EXPECT_NEAR(marker["x"].get<double>(), 100.1e6, 250);
  auto const levels = frame_levels(*frame);
  ASSERT_EQ(levels.size(), 4096U);
  EXPECT_NEAR(*std::ranges::max_element(levels), 0.0F, 0.02F); // flat top: the reading between two bins
  EXPECT_LT(levels[2048 - 410], -50.0F);                       // the image of the tone stays empty
}

TEST_F(IqServer, AWatchWithoutStreamChoicesComputesNoSpectrum) {
  watch(client, device);
  // another client's spectrum proves that samples come; the first must have got no frame by then
  ClientId const other = hello();
  watch_spectrum(other);
  ASSERT_NE(spectrum(other, [](nlohmann::json const &) { return true; }), nullptr);
  while(auto const message = next_message(*manager, client, std::chrono::milliseconds(0))) {
    EXPECT_EQ(message->frame, nullptr);
  }
}

TEST_F(IqServer, ANoiseMarkerReadsTheSpectrumsRbwFromItsProvenance) {
  ASSERT_TRUE(
      ask(client, "measure.set", {{"stream", "rx.spectrum"}, {"markers", {{{"id", "M1"}, {"kind", "noise"}, {"x", 100.3e6}}}}}).contains("result"));
  watch_spectrum(client);
  auto const frame = spectrum(client, [](auto const &header) { return header.contains("measure"); });
  ASSERT_NE(frame, nullptr);
  auto const header = frame_header(frame);
  auto const marker = header["measure"]["markers"][0];
  // A power mean of FFTs and a noise bandwidth of fft.rbw: the level less 10 log10(RBW), without a detector correction.
  ASSERT_TRUE(marker.contains("noise")) << marker.dump();
  double const rbw = header["provenance"]["fft.rbw"];
  EXPECT_NEAR(marker["noise"].get<double>(), marker["y"].get<double>() - (10 * std::log10(rbw)), 0.001);
  EXPECT_TRUE(marker["warnings"].empty()) << marker.dump();
}

TEST_F(IqServer, TwoClientsKeepTheirOwnSpectrumSettings) {
  ClientId const second = hello();
  ASSERT_TRUE(ask(second, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"rbw", 1000}, {"window", "hann"}}}}).contains("result"));
  watch_spectrum(client);
  watch_spectrum(second);
  auto const first_frame = spectrum(client, [](auto const &) { return true; });
  auto const second_frame = spectrum(second, [](auto const &) { return true; });
  ASSERT_NE(first_frame, nullptr);
  ASSERT_NE(second_frame, nullptr);
  EXPECT_EQ(frame_header(first_frame)["provenance"]["fft.size"], 4096);
  EXPECT_NEAR(frame_header(second_frame)["provenance"]["fft.rbw"].get<double>(), 1000.0, 30.0);
  EXPECT_EQ(frame_header(second_frame)["provenance"]["fft.window"], "hann");
  ASSERT_TRUE(ask(second, "measure.set", {{"stream", "rx.spectrum"}, {"spectrum", {{"detector", "peak"}}}}).contains("result"));
  EXPECT_NE(spectrum(second, [](auto const &header) { return header["provenance"]["fft.detector"] == "peak"; }), nullptr);
}

TEST_F(IqServer, SpectrumSettingsThatBreakARuleAreRefusedWithAMessage) {
  auto const refused = [&](nlohmann::json const &spectrum_settings, std::string const &stream) {
    auto const answer = ask(client, "measure.set", {{"stream", stream}, {"spectrum", spectrum_settings}});
    return answer.contains("error") ? answer["error"]["message"].get<std::string>() : answer.dump();
  };
  EXPECT_EQ(refused(3, "rx.spectrum"), "spectrum is not an object");
  EXPECT_EQ(refused({{"rbw", -1}}, "rx.spectrum"), "spectrum.rbw is not a number of at least 0");
  EXPECT_EQ(refused({{"rbw", "1k"}}, "rx.spectrum"), "spectrum.rbw is not a number");
  EXPECT_EQ(refused({{"window", "kaiser"}}, "rx.spectrum"), "spectrum.window is not rectangle, hann, blackman_harris or flat_top");
  EXPECT_EQ(refused({{"detector", "rms"}}, "rx.spectrum"), "spectrum.detector is not average or peak");
  ASSERT_TRUE(ask(client, "device.write", {{"changes", nlohmann::json::array({nlohmann::json::array({"mode", "analyzer"})})}}).contains("result"));
  EXPECT_EQ(refused(nlohmann::json::object(), "spectrum"), "spectrum applies only to a computed spectrum stream");
}

} // namespace
