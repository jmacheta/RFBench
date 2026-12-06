// The instrument wrappers and driver.hpp, against the built-in sim plugin and a small driver of the test.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include <gtest/gtest.h>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/plugins.hpp"

namespace {

using rfbench::driver::fail;
using rfbench::driver::Result;

constexpr std::uint32_t tiny_points = 5000; // more than the default buffer
constexpr std::array<char const *, 2> tiny_capabilities{RFBENCH_SPECTRUM_V1, nullptr};

// A driver whose centers 666 and 777 make configure throw and fail with a long message, and whose traces need a larger buffer.
class TinyInstrument {
public:
  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = tiny_capabilities.data();
    return {};
  }
  static void const *capability(std::string_view id) noexcept {
    return id == RFBENCH_SPECTRUM_V1 ? &rfbench::driver::spectrum_v1<TinyInstrument> : nullptr;
  }
  static void abort() noexcept {}
  static Result limits(RfbenchSpectrumLimits &) { return {}; }
  static Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &) {
    if(requested.center_hz == 666) {
      throw std::runtime_error("boom");
    }
    if(requested.center_hz == 777) {
      std::string message;
      for(int i = 0; i < 300; ++i) {
        message += "\xC3\xA9"; // 600 bytes of é
      }
      return fail(RFBENCH_ERROR_DEVICE, message, 5);
    }
    return {};
  }
  static Result acquire(std::int64_t, RfbenchTrace &trace, RfbenchSpectrumSettings &) {
    trace.points = tiny_points;
    if(trace.capacity < tiny_points) {
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "needs more");
    }
    for(std::uint32_t point = 0; point < tiny_points; ++point) {
      trace.levels[point] = static_cast<float>(point);
    }
    return {};
  }
};

RfbenchStatus tiny_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, []() -> Result { return fail(RFBENCH_ERROR_DEVICE, "no bus"); });
}

RfbenchStatus tiny_open(RfbenchHost const *, char const *, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<TinyInstrument>().release();
    instrument->ops = &rfbench::driver::instrument_ops<TinyInstrument>;
    return {};
  });
}

// The one device of the "old" driver comes from a structure without the label field, which holds a pointer that must not be read.
RfbenchStatus old_discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *) noexcept {
  RfbenchDeviceInfo const device{.struct_size = offsetof(RfbenchDeviceInfo, label),
                                 .reserved0 = 0,
                                 .address = "old:1",
                                 .vendor = "Old",
                                 .model = "Model",
                                 .serial = "7",
                                 .label = reinterpret_cast<char const *>(1)};
  found(context, &device);
  return RFBENCH_OK;
}

constexpr RfbenchDriver tiny_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "tiny", .discover = tiny_discover, .open = tiny_open};
constexpr RfbenchDriver old_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "old", .discover = old_discover, .open = tiny_open};
constexpr std::array<RfbenchDriver const *, 2> tiny_drivers{&tiny_driver, &old_driver};
constexpr RfbenchPlugin tiny_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .abi_version = RFBENCH_PLUGIN_ABI_VERSION,
                                    .name = "tiny",
                                    .version = "1",
                                    .drivers = tiny_drivers.data(),
                                    .driver_count = 2,
                                    .reserved0 = 0,
                                    .shutdown = nullptr};

[[maybe_unused]] bool const tiny_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &tiny_plugin; });

/**
 * Opens the sim's spectrum analyzer.
 *
 * @return the instrument
 */
[[nodiscard]] rfbench::Instrument open_sim() {
  auto instrument = rfbench::Instrument::open("sim:spectrum");
  EXPECT_TRUE(instrument.has_value());
  return std::move(instrument).value();
}

/**
 * Makes a request for a frequency range.
 *
 * @param center_hz the center
 * @param span_hz the span
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings range(double center_hz, double span_hz) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = center_hz;
  settings.span_hz = span_hz;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY;
  return settings;
}

} // namespace

TEST(Instrument, DiscoversTheSimAndSkipsAFailingDriver) {
  auto const devices = rfbench::discover();
  ASSERT_EQ(devices.size(), 3U); // the sim's two and the old driver's
  auto const sim = std::ranges::find(devices, std::string{"sim"}, &rfbench::DeviceInfo::driver);
  ASSERT_NE(sim, devices.end());
  EXPECT_EQ(sim->address, "sim:spectrum");
  EXPECT_EQ(sim->vendor, "RFBench");
  EXPECT_EQ(sim->model, "Simulated spectrum analyzer");
}

TEST(Instrument, ReadsOnlyTheFieldsOfADeviceStructureThatItsSizeCovers) {
  auto const devices = rfbench::discover();
  auto const old = std::ranges::find(devices, std::string{"old"}, &rfbench::DeviceInfo::driver);
  ASSERT_NE(old, devices.end());
  EXPECT_EQ(old->address, "old:1");
  EXPECT_EQ(old->serial, "7");
  EXPECT_EQ(old->label, "");
}

TEST(Instrument, OpensAndDescribesTheSim) {
  auto const instrument = open_sim();
  auto const identity = instrument.identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->vendor, "RFBench");
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1", "signal_source.v1"}));
  EXPECT_TRUE(instrument.spectrum().has_value());
}

TEST(Instrument, RefusesBadAddresses) {
  EXPECT_EQ(rfbench::Instrument::open("spectrum").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(rfbench::Instrument::open("nothing:1").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(rfbench::Instrument::open("sim:other").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(Instrument, SpectrumSurvivesAMoveOfTheInstrument) {
  auto first = open_sim();
  auto const spectrum = first.spectrum().value();
  rfbench::Instrument const second = std::move(first);
  EXPECT_TRUE(spectrum.settings().has_value());
}

TEST(DeviceSettings, TheSimDescribesOneSettingOfEachType) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = instrument->device_settings();
  ASSERT_TRUE(settings.has_value());
  auto const descriptors = settings->describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 8U);
  auto const find = [&](std::string const &name) -> rfbench::SettingDescriptor const & {
    return *std::ranges::find(*descriptors, name, &rfbench::SettingDescriptor::name);
  };
  EXPECT_EQ(find("sim.noise_figure_db").type, RFBENCH_VALUE_NUMBER);
  EXPECT_EQ(find("sim.noise_figure_db").unit, "dB");
  EXPECT_EQ(find("sim.noise_figure_db").range.max, 40.0);
  EXPECT_EQ(find("sim.tone_on").type, RFBENCH_VALUE_BOOL);
  EXPECT_TRUE(std::isnan(find("sim.tone_on").range.min));
  EXPECT_EQ(find("sim.averages").type, RFBENCH_VALUE_INTEGER);
  EXPECT_EQ(find("sim.window").choices, (std::vector<std::string>{"hann", "flat_top", "rectangular"}));
  EXPECT_EQ(find("sim.note").type, RFBENCH_VALUE_TEXT);
  EXPECT_EQ(find("sim.temperature_c").flags, RFBENCH_SETTING_READ_ONLY);
  EXPECT_EQ(find("sim.output_on").flags, RFBENCH_SETTING_OUTPUT);
}

TEST(DeviceSettings, SetReturnsWhatTheDeviceTookAndGetReadsItBack) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = *instrument->device_settings();
  EXPECT_TRUE(settings.get("sim.tone_on")->boolean);
  EXPECT_EQ(settings.get("sim.temperature_c")->number, 25.0);
  auto const generation = instrument->spectrum()->settings()->settings_generation;
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::driver::number_value(12.5))->number, 12.5);
  EXPECT_EQ(settings.get("sim.noise_figure_db")->number, 12.5);
  EXPECT_EQ(settings.set("sim.averages", rfbench::driver::integer_value(8))->integer, 8);
  EXPECT_STREQ(settings.set("sim.window", rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, "flat_top"))->text, "flat_top");
  EXPECT_STREQ(settings.set("sim.note", rfbench::driver::text_value(RFBENCH_VALUE_TEXT, "hello"))->text, "hello");
  EXPECT_TRUE(settings.set("sim.output_on", rfbench::driver::bool_value(true))->boolean);
  EXPECT_NE(instrument->spectrum()->settings()->settings_generation, generation);
  auto const same = instrument->spectrum()->settings()->settings_generation;
  EXPECT_TRUE(settings.set("sim.output_on", rfbench::driver::bool_value(true)).has_value());
  EXPECT_EQ(instrument->spectrum()->settings()->settings_generation, same) << "a value that does not change keeps the generation";
}

TEST(DeviceSettings, TheSimRefusesWhatTheDescriptorForbids) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = *instrument->device_settings();
  EXPECT_EQ(settings.get("sim.nothing").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("sim.nothing", rfbench::driver::bool_value(true)).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("sim.temperature_c", rfbench::driver::number_value(1.0)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.tone_on", rfbench::driver::number_value(1.0)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::driver::number_value(41.0)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::driver::number_value(std::nan(""))).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.averages", rfbench::driver::integer_value(0)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.window", rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, "gauss")).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.get("sim.noise_figure_db")->number, 0.0) << "a refused value changes nothing";
}

TEST(DeviceSettings, AnInstrumentWithoutTheCapabilityHasNone) {
  auto const instrument = rfbench::Instrument::open("tiny:one");
  ASSERT_TRUE(instrument.has_value());
  EXPECT_FALSE(instrument->device_settings().has_value());
}

TEST(DeviceSettings, TheSimsNoiseFigureRaisesTheNoiseFloorAndTheToneCanBeSwitchedOff) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = *instrument->device_settings();
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings around_tone = rfbench::make_spectrum_settings();
  around_tone.center_hz = 1e9;
  around_tone.span_hz = 10e6;
  around_tone.points = 101;
  around_tone.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
  ASSERT_TRUE(spectrum.configure(around_tone).has_value());
  auto const peak_and_median = [&] {
    auto const trace = spectrum.acquire(std::chrono::seconds{5});
    EXPECT_TRUE(trace.has_value());
    std::vector<float> sorted = trace->levels;
    std::ranges::nth_element(sorted, sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2));
    return std::pair{*std::ranges::max_element(trace->levels), sorted[sorted.size() / 2]};
  };
  auto const [tone, floor] = peak_and_median();
  EXPECT_GT(tone, floor + 40.0F);
  ASSERT_TRUE(settings.set("sim.noise_figure_db", rfbench::driver::number_value(20.0)).has_value());
  EXPECT_NEAR(peak_and_median().second - floor, 20.0F, 2.0F);
  ASSERT_TRUE(settings.set("sim.tone_on", rfbench::driver::bool_value(false)).has_value());
  EXPECT_LT(peak_and_median().first, floor + 20.0F + 15.0F) << "no tone above the noise";
}

TEST(Spectrum, ReportsLimits) {
  auto const instrument = open_sim();
  auto const limits = instrument.spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->rbw_values, (std::vector<double>{1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6}));
  EXPECT_EQ(limits->limits.rbw_values, nullptr);
  EXPECT_EQ(limits->limits.points.max, 10001.0);
  EXPECT_DOUBLE_EQ(limits->limits.rbw_enbw_ratio, 1.065);
  EXPECT_TRUE(std::isnan(limits->limits.vbw_hz.min));
}

TEST(Spectrum, RoundsTheRbwAndReportsWhatItApplied) {
  auto const instrument = open_sim();
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = range(1e9, 10e6);
  request.rbw_hz = 20e3;
  request.rbw_auto = false;
  request.points = 101;
  request.fields |= RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_POINTS;
  auto const applied = spectrum.configure(request);
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->rbw_hz, 30e3); // the nearest of the set on a logarithmic scale
  EXPECT_FALSE(applied->rbw_auto);
  EXPECT_EQ(applied->points, 101U);
  EXPECT_EQ(applied->center_hz, 1e9);
  EXPECT_TRUE(std::isnan(applied->vbw_hz));
  EXPECT_EQ(spectrum.settings()->rbw_hz, 30e3);
  RfbenchSpectrumSettings automatic = rfbench::make_spectrum_settings();
  automatic.rbw_auto = true;
  automatic.fields = RFBENCH_SPECTRUM_RBW;
  EXPECT_EQ(spectrum.configure(automatic)->rbw_hz, 100e3); // 10 MHz over 101 points
}

TEST(Spectrum, AcquiresTheToneAtOneGigahertz) {
  auto const instrument = open_sim();
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = range(1e9, 10e6);
  request.points = 101;
  request.fields |= RFBENCH_SPECTRUM_POINTS;
  ASSERT_TRUE(spectrum.configure(request).has_value());
  auto const first = spectrum.acquire(std::chrono::seconds{1});
  ASSERT_TRUE(first.has_value());
  ASSERT_EQ(first->levels.size(), 101U);
  auto const peak = std::ranges::max_element(first->levels);
  auto const index = static_cast<double>(peak - first->levels.begin());
  EXPECT_NEAR(first->start_hz + index * (first->stop_hz - first->start_hz) / 100, 1e9, first->applied.rbw_hz);
  EXPECT_NEAR(*peak, -30.0F, 1.0F);
  EXPECT_EQ(first->unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(first->calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(first->time_source, RFBENCH_TIME_HOST);
  EXPECT_EQ(first->level_accuracy_db, 1.0);
  EXPECT_LE(first->start_ns, first->end_ns);
  EXPECT_EQ(first->applied.points, 101U);
  auto const second = spectrum.acquire(std::chrono::seconds{1});
  EXPECT_NE(first->levels, second->levels); // every acquire is a new sweep
}

TEST(Spectrum, CountsTheGenerationsOfItsSettings) {
  auto const instrument = open_sim();
  auto const spectrum = *instrument.spectrum();
  EXPECT_EQ(spectrum.settings()->settings_generation, 1U);
  EXPECT_EQ(spectrum.configure(range(1e9, 10e6))->settings_generation, 2U);
  EXPECT_EQ(spectrum.configure(range(1e9, 10e6))->settings_generation, 2U) << "nothing changed";
  EXPECT_EQ(spectrum.settings()->settings_generation, 2U);
  EXPECT_EQ(spectrum.configure(range(1e9, 10e9)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(spectrum.settings()->settings_generation, 2U) << "a refused request changes nothing";
  auto const first = spectrum.acquire(std::chrono::seconds{1});
  EXPECT_EQ(first->settings_generation, 2U);
  EXPECT_EQ(first->applied.settings_generation, 2U);
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.rbw_hz = 1e6;
  request.rbw_auto = false;
  request.fields = RFBENCH_SPECTRUM_RBW;
  EXPECT_EQ(spectrum.configure(request)->settings_generation, 3U);
  EXPECT_EQ(spectrum.acquire(std::chrono::seconds{1})->settings_generation, 3U);
}

TEST(Spectrum, RefusesWhatItDoesNotHave) {
  auto const instrument = open_sim();
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = 1ULL << 63U;
  auto const unknown_bit = spectrum.configure(request);
  EXPECT_EQ(unknown_bit.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unknown_bit.error().field, 1ULL << 63U);
  request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_DETECTOR;
  request.detector = static_cast<RfbenchDetector>(99);
  EXPECT_EQ(spectrum.configure(request).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(spectrum.configure(range(1e9, 10e9)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(spectrum.acquire(std::chrono::nanoseconds{-1}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(Spectrum, AcquireRetriesOnceWithALargerBuffer) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  ASSERT_TRUE(instrument.has_value());
  auto const trace = instrument->spectrum()->acquire(std::chrono::seconds{1});
  ASSERT_TRUE(trace.has_value());
  ASSERT_EQ(trace->levels.size(), tiny_points);
  EXPECT_EQ(trace->levels.back(), static_cast<float>(tiny_points - 1));
  EXPECT_TRUE(std::isnan(trace->level_accuracy_db));
}

TEST(Driver, DiscoverFailureIsLogged) { EXPECT_EQ(rfbench::discover().size(), 3U) << "the sim's and the old driver's, not the failing one's"; }

TEST(Driver, ThunkTurnsAnExceptionIntoInternal) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  auto const error = instrument->spectrum()->configure(range(666, 1)).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_INTERNAL);
  EXPECT_EQ(error.message, "boom");
}

TEST(Driver, MessagesAreCutAtACharacterBoundary) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  auto const error = instrument->spectrum()->configure(range(777, 1)).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_DEVICE);
  EXPECT_EQ(error.field, 5U);
  EXPECT_EQ(error.message.size(), 510U); // 255 whole characters; a 511th byte would be half of one
  EXPECT_EQ(error.message.substr(508), "\xC3\xA9");
}

TEST(Driver, FillErrorKeepsShortMessagesWhole) {
  RfbenchError error{};
  rfbench::driver::fill_error(error, "abc", 2);
  EXPECT_STREQ(error.message, "abc");
  EXPECT_EQ(error.field, 2U);
  rfbench::driver::fill_error(error, std::string(600, 'a'));
  EXPECT_EQ(std::string{error.message}.size(), 511U);
}

TEST(Driver, MessagesWithRawDeviceBytesAreMadeValidUtf8) {
  RfbenchError error{};
  using namespace std::string_view_literals;
  rfbench::driver::fill_error(error, "a\xFF"
                                     "b\xC3"
                                     "c\xC0\x80"
                                     "d\xED\xA0\x80"
                                     "e\xF4\x90\x80\x80"
                                     "f\xE2\x82"sv); // stray, truncated, overlong, surrogate, too large
  EXPECT_STREQ(error.message, "a?b?c??d???e????f??");
  rfbench::driver::fill_error(error, "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80"); // é € and an emoji stay
  EXPECT_STREQ(error.message, "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80");
  rfbench::driver::fill_error(error, "x\0y"sv);
  EXPECT_STREQ(error.message, "x?y");
  rfbench::driver::fill_error(error, std::string(510, 'a') + "\xC3\xA9" + "z"); // the 2-byte character would end at 512
  EXPECT_EQ(std::string{error.message}.size(), 510U);
  rfbench::driver::fill_error(error, std::string(600, '\xFF'));
  EXPECT_EQ(std::string{error.message}, std::string(511, '?'));
}

TEST(AbortGate, AnAbortDuringACallIsNeverLostAndOnlyHitsThatCall) {
  rfbench::driver::AbortGate gate;
  std::atomic<std::uint64_t> aborts_started = 0;
  std::atomic<std::uint64_t> aborts_returned = 0;
  std::atomic<bool> stop = false;
  std::thread aborter{[&] {
    while(!stop) {
      ++aborts_started;
      gate.abort();
      ++aborts_returned;
    }
  }};
  std::uint64_t spurious = 0;
  for(int round = 0; round < 20000; ++round) {
    std::uint64_t const returned_before = aborts_returned;
    {
      rfbench::driver::AbortGate::Call const call{gate};
      bool const aborted = gate.aborted();
      std::uint64_t const started_after = aborts_started;
      // an abort that returned before the call began cannot have marked it
      if(aborted && started_after <= returned_before) {
        ++spurious;
      }
    }
  }
  stop = true;
  aborter.join();
  EXPECT_EQ(spurious, 0U);
  EXPECT_FALSE(gate.aborted()) << "no call runs";
}

TEST(AbortGate, AnAbortThatArrivesWhileACallRunsEndsIt) {
  constexpr std::uint64_t rounds = 5000;
  rfbench::driver::AbortGate gate;
  std::atomic<std::uint64_t> calls_begun = 0;
  std::atomic<std::uint64_t> aborts_done = 0;
  auto wait_for_count = [](std::atomic<std::uint64_t> &counter, std::uint64_t count) {
    for(std::uint64_t seen = counter; seen < count; seen = counter) {
      counter.wait(seen);
    }
  };
  std::thread aborter{[&] {
    for(std::uint64_t round = 1; round <= rounds; ++round) {
      wait_for_count(calls_begun, round);
      gate.abort(); // the call runs: this abort must not be lost
      ++aborts_done;
      aborts_done.notify_one();
    }
  }};
  std::uint64_t missed = 0;
  for(std::uint64_t round = 1; round <= rounds; ++round) {
    rfbench::driver::AbortGate::Call const call{gate};
    ++calls_begun;
    calls_begun.notify_one();
    wait_for_count(aborts_done, round);
    missed += gate.aborted() ? 0U : 1U;
  }
  aborter.join();
  EXPECT_EQ(missed, 0U);
}

TEST(Driver, StructuresAreCopiedWithinBothSizes) {
  RfbenchSpectrumSettings caller = rfbench::make_spectrum_settings();
  caller.struct_size = offsetof(RfbenchSpectrumSettings, rbw_hz); // an older caller without the later fields
  caller.points = 7;
  auto local = rfbench::driver::import_struct(caller);
  EXPECT_EQ(local.struct_size, sizeof(RfbenchSpectrumSettings));
  EXPECT_EQ(local.points, 7U);
  EXPECT_EQ(local.rbw_hz, 0.0);
  local.points = 8;
  local.rbw_hz = 5.0;
  rfbench::driver::export_struct(local, caller);
  EXPECT_EQ(caller.points, 8U);
  EXPECT_TRUE(std::isnan(caller.rbw_hz));
  EXPECT_EQ(caller.struct_size, offsetof(RfbenchSpectrumSettings, rbw_hz));
}
