// The instrument wrappers and driver.hpp, against the built-in sim plugin and a small driver of the test.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>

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
  static std::uint32_t capability_count() noexcept { return 1; }
  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the tiny instrument has one capability instance");
    }
    info.index = 0;
    info.id = RFBENCH_SPECTRUM_V1;
    info.name = "analyzer";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }
  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    return index == 0 ? RfbenchCapability{.self = this, .ops = &rfbench::driver::spectrum_v1<TinyInstrument>} : RfbenchCapability{};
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
    if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < tiny_points) {
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "needs more");
    }
    auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
    for(std::uint32_t point = 0; point < tiny_points; ++point) {
      levels[point] = static_cast<float>(point);
    }
    trace.levels.channels = 1;
    tiny_trace_buffer = trace.levels.data; // where the driver wrote: the consumer must see exactly this
    return {};
  }

  static void const *tiny_trace_buffer; // the buffer of the last acquire, for the zero-copy test
};

void const *TinyInstrument::tiny_trace_buffer = nullptr;

// A driver whose results carry enumeration values the host does not know: every one of them must come back as the UNKNOWN member.
class BadEnumInstrument {
public:
  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = tiny_capabilities.data();
    return {};
  }
  static std::uint32_t capability_count() noexcept { return 2; }
  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index >= 2) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the bad instrument has two capability instances");
    }
    info.index = 0;
    info.id = index == 0 ? RFBENCH_SPECTRUM_V1 : RFBENCH_DEVICE_SETTINGS_V1;
    info.name = index == 0 ? "analyzer" : "settings";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }
  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    if(index == 0) {
      return {.self = this, .ops = &rfbench::driver::spectrum_v1<BadEnumInstrument>};
    }
    return index == 1 ? RfbenchCapability{.self = this, .ops = &rfbench::driver::device_settings_v1<BadEnumInstrument>} : RfbenchCapability{};
  }
  static void abort() noexcept {}
  static Result limits(RfbenchSpectrumLimits &limits) {
    limits.unit = static_cast<RfbenchLevelUnit>(99);
    return {};
  }
  static Result configure(RfbenchSpectrumSettings const &, RfbenchSpectrumSettings &applied) {
    applied.detector = static_cast<RfbenchDetector>(77);
    applied.trace_mode = static_cast<RfbenchTraceMode>(77);
    applied.trigger.source = static_cast<RfbenchTriggerSource>(77); // an unknown source, mapped to SOURCE_UNKNOWN by the host
    applied.frequency_reference = static_cast<RfbenchFrequencyReference>(77);
    return {};
  }
  static Result acquire(std::int64_t, RfbenchTrace &trace, RfbenchSpectrumSettings &) {
    trace.points = 1;
    rfbench::driver::buffer_channel<float>(trace.levels, 0)[0] = 0.0F;
    trace.levels.channels = 1;
    trace.unit = static_cast<RfbenchLevelUnit>(99);
    trace.calibration = static_cast<RfbenchCalibration>(99);
    trace.start.source = 99;
    trace.end.source = 99;
    return {};
  }
  static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) {
    if(descriptor != nullptr && index == 0) {
      descriptor->type = static_cast<RfbenchValueType>(42);
      descriptor->name = "bad.type";
    }
    return 1;
  }
  static Result get(std::string_view, RfbenchValue &value) {
    value.type = static_cast<RfbenchValueType>(42);
    return {};
  }
  static Result set(std::string_view, RfbenchValue const &, RfbenchValue &applied) {
    applied.type = static_cast<RfbenchValueType>(42);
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

RfbenchStatus bad_open(RfbenchHost const *, char const *, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<BadEnumInstrument>().release();
    instrument->ops = &rfbench::driver::instrument_ops<BadEnumInstrument>;
    return {};
  });
}

// A driver whose table leaves abort out; the host must refuse it and still close the instrument it opened.
std::atomic<int> incomplete_closes = 0;
RfbenchInstrumentOps const incomplete_ops = [] {
  RfbenchInstrumentOps ops = rfbench::driver::instrument_ops<TinyInstrument>;
  ops.abort = nullptr;
  ops.close = +[](void *self) noexcept {
    ++incomplete_closes;
    delete static_cast<TinyInstrument *>(self);
  };
  return ops;
}();

// A driver that enumerates an instance with an empty name, which the host must refuse.
class UnnamedInstrument {
public:
  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = tiny_capabilities.data();
    return {};
  }
  static std::uint32_t capability_count() noexcept { return 1; }
  static Result capability_info(std::uint32_t, RfbenchCapabilityInfo &info) {
    info.index = 0;
    info.id = RFBENCH_SPECTRUM_V1;
    info.name = "";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }
  RfbenchCapability capability_ops(std::uint32_t) noexcept { return {.self = this, .ops = &rfbench::driver::spectrum_v1<UnnamedInstrument>}; }
  static void abort() noexcept {}
  static Result limits(RfbenchSpectrumLimits &) { return {}; }
  static Result configure(RfbenchSpectrumSettings const &, RfbenchSpectrumSettings &) { return {}; }
  static Result acquire(std::int64_t, RfbenchTrace &, RfbenchSpectrumSettings &) { return {}; }
};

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

// A driver that enumerates the same capability instance twice, which the host must refuse.
class DuplicateInstrument {
public:
  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = tiny_capabilities.data();
    return {};
  }
  static std::uint32_t capability_count() noexcept { return 2; }
  static Result capability_info(std::uint32_t, RfbenchCapabilityInfo &info) {
    info.index = 0;
    info.id = RFBENCH_SPECTRUM_V1;
    info.name = "analyzer";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }
  RfbenchCapability capability_ops(std::uint32_t) noexcept { return {.self = this, .ops = &rfbench::driver::spectrum_v1<DuplicateInstrument>}; }
  static void abort() noexcept {}
  static Result limits(RfbenchSpectrumLimits &) { return {}; }
  static Result configure(RfbenchSpectrumSettings const &, RfbenchSpectrumSettings &) { return {}; }
  static Result acquire(std::int64_t, RfbenchTrace &, RfbenchSpectrumSettings &) { return {}; }
};

RfbenchStatus dup_open(RfbenchHost const *, char const *, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<DuplicateInstrument>().release();
    instrument->ops = &rfbench::driver::instrument_ops<DuplicateInstrument>;
    return {};
  });
}

RfbenchStatus incomplete_open(RfbenchHost const *, char const *, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<TinyInstrument>().release();
    instrument->ops = &incomplete_ops;
    return {};
  });
}

RfbenchStatus unnamed_open(RfbenchHost const *, char const *, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<UnnamedInstrument>().release();
    instrument->ops = &rfbench::driver::instrument_ops<UnnamedInstrument>;
    return {};
  });
}

RfbenchStatus bad_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) noexcept { return RFBENCH_OK; }

constexpr RfbenchDriver tiny_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "tiny", .discover = tiny_discover, .open = tiny_open};
constexpr RfbenchDriver old_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "old", .discover = old_discover, .open = tiny_open};
constexpr RfbenchDriver bad_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "bad", .discover = bad_discover, .open = bad_open};
constexpr RfbenchDriver dup_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "dup", .discover = bad_discover, .open = dup_open};
constexpr RfbenchDriver incomplete_driver{
    .struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "incomplete", .discover = bad_discover, .open = incomplete_open};
constexpr RfbenchDriver unnamed_driver{
    .struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "unnamed", .discover = bad_discover, .open = unnamed_open};
constexpr std::array<RfbenchDriver const *, 6> tiny_drivers{&tiny_driver, &old_driver, &bad_driver, &dup_driver, &incomplete_driver, &unnamed_driver};
constexpr RfbenchPlugin tiny_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                    .name = "tiny",
                                    .version = "1",
                                    .drivers = tiny_drivers.data(),
                                    .driver_count = 6,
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
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 12.5})->number, 12.5);
  EXPECT_EQ(settings.get("sim.noise_figure_db")->number, 12.5);
  EXPECT_EQ(settings.set("sim.averages", rfbench::Value{.type = RFBENCH_VALUE_INTEGER, .integer = 8})->integer, 8);
  EXPECT_EQ(settings.set("sim.window", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "flat_top"})->text, "flat_top");
  EXPECT_EQ(settings.set("sim.note", rfbench::Value{.type = RFBENCH_VALUE_TEXT, .text = "hello"})->text, "hello");
  EXPECT_TRUE(settings.set("sim.output_on", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true})->boolean);
  EXPECT_NE(instrument->spectrum()->settings()->settings_generation, generation);
  auto const same = instrument->spectrum()->settings()->settings_generation;
  EXPECT_TRUE(settings.set("sim.output_on", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true}).has_value());
  EXPECT_EQ(instrument->spectrum()->settings()->settings_generation, same) << "a value that does not change keeps the generation";
}

TEST(DeviceSettings, AChangedTextStartsANewGeneration) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = *instrument->device_settings();
  auto const spectrum = *instrument->spectrum();
  auto const before = spectrum.settings()->settings_generation;
  EXPECT_EQ(settings.set("sim.window", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "flat_top"})->text, "flat_top");
  auto const changed = spectrum.settings()->settings_generation;
  EXPECT_NE(changed, before) << "a different text is a change";
  EXPECT_EQ(settings.get("sim.window")->text, "flat_top") << "the stored text is the new one, not an alias of the old";
  EXPECT_TRUE(settings.set("sim.window", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "flat_top"}).has_value());
  EXPECT_EQ(spectrum.settings()->settings_generation, changed) << "the same text again changes nothing";
}

TEST(DeviceSettings, TheSimRefusesWhatTheDescriptorForbids) {
  auto const instrument = rfbench::Instrument::open("sim:spectrum");
  ASSERT_TRUE(instrument.has_value());
  auto const settings = *instrument->device_settings();
  EXPECT_EQ(settings.get("sim.nothing").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("sim.nothing", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true}).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("sim.temperature_c", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 1.0}).error().status,
            RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.tone_on", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 1.0}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 41.0}).error().status,
            RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = std::nan("")}).error().status,
            RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.averages", rfbench::Value{.type = RFBENCH_VALUE_INTEGER, .integer = 0}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.set("sim.window", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "gauss"}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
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
    auto const levels = trace->levels();
    std::vector<float> sorted(levels.begin(), levels.end());
    std::ranges::nth_element(sorted, sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2));
    return std::pair{*std::ranges::max_element(levels), sorted[sorted.size() / 2]};
  };
  auto const [tone, floor] = peak_and_median();
  EXPECT_GT(tone, floor + 40.0F);
  ASSERT_TRUE(settings.set("sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 20.0}).has_value());
  EXPECT_NEAR(peak_and_median().second - floor, 20.0F, 2.0F);
  ASSERT_TRUE(settings.set("sim.tone_on", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = false}).has_value());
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
  ASSERT_EQ(first->levels().size(), 101U);
  auto const peak = std::ranges::max_element(first->levels());
  auto const index = static_cast<double>(peak - first->levels().begin());
  EXPECT_NEAR(first->spectrum()->start_hz + index * (first->spectrum()->stop_hz - first->spectrum()->start_hz) / 100, 1e9,
              first->spectrum()->applied.rbw_hz);
  EXPECT_NEAR(*peak, -30.0F, 1.0F);
  EXPECT_EQ(first->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(first->header.calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(first->header.time.source, RFBENCH_TIME_HOST);
  EXPECT_EQ(first->spectrum()->level_accuracy_db, 1.0);
  EXPECT_LE(first->header.time.ns, first->spectrum()->end.ns);
  EXPECT_EQ(first->spectrum()->applied.points, 101U);
  EXPECT_EQ(first->header.capability_id, RFBENCH_SPECTRUM_V1);
  EXPECT_EQ(first->header.capability_index, 0U);
  auto const second = spectrum.acquire(std::chrono::seconds{1});
  EXPECT_FALSE(std::ranges::equal(first->levels(), second->levels())); // every acquire is a new sweep
}

TEST(Spectrum, TheConsumerSeesTheBufferTheDriverWrote) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  ASSERT_TRUE(instrument.has_value());
  auto const trace = instrument->spectrum()->acquire(std::chrono::seconds{1});
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(static_cast<void const *>(trace->levels().data()), TinyInstrument::tiny_trace_buffer);
  EXPECT_EQ(trace->data.channels, 1U);
  EXPECT_TRUE(trace->negative_levels().empty());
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
  EXPECT_EQ(first->header.settings_generation, 2U);
  EXPECT_EQ(first->spectrum()->applied.settings_generation, 2U);
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.rbw_hz = 1e6;
  request.rbw_auto = false;
  request.fields = RFBENCH_SPECTRUM_RBW;
  EXPECT_EQ(spectrum.configure(request)->settings_generation, 3U);
  EXPECT_EQ(spectrum.acquire(std::chrono::seconds{1})->header.settings_generation, 3U);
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
  ASSERT_EQ(trace->levels().size(), tiny_points);
  EXPECT_EQ(trace->levels().back(), static_cast<float>(tiny_points - 1));
  EXPECT_TRUE(std::isnan(trace->spectrum()->level_accuracy_db));
}

TEST(Driver, DiscoverFailureIsLogged) { EXPECT_EQ(rfbench::discover().size(), 3U) << "the sim's and the old driver's, not the failing one's"; }

TEST(Driver, ThunkTurnsAnExceptionIntoInternal) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  auto const error = instrument->spectrum()->configure(range(666, 1)).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_INTERNAL);
  EXPECT_EQ(error.message, "boom");
}

TEST(Driver, MessagesArriveWholeAndValidUtf8) {
  auto const instrument = rfbench::Instrument::open("tiny:x");
  auto const error = instrument->spectrum()->configure(range(777, 1)).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_DEVICE);
  EXPECT_EQ(error.field, 5U);
  EXPECT_EQ(error.message.size(), 600U); // 300 whole characters, none cut
  EXPECT_EQ(error.message.substr(598), "\xC3\xA9");
}

// The capability instances of an instrument as {id, index, name} strings, for comparison.
[[nodiscard]] std::vector<std::string> instance_names(std::vector<rfbench::CapabilityInstance> const &instances) {
  std::vector<std::string> names;
  for(rfbench::CapabilityInstance const &instance : instances) {
    names.push_back(instance.id + "#" + std::to_string(instance.index) + " " + instance.name);
  }
  return names;
}

TEST(Instrument, ListsTheCapabilityInstancesOfTheSim) {
  auto const spectrum = open_sim();
  auto const instances = spectrum.capabilities();
  ASSERT_TRUE(instances.has_value());
  EXPECT_EQ(instance_names(*instances),
            (std::vector<std::string>{"spectrum.v1#0 analyzer", "device_settings.v1#0 settings", "signal_source.v1#0 output"}));
  EXPECT_TRUE(
      std::ranges::all_of(*instances, [](rfbench::CapabilityInstance const &instance) { return instance.flags == RFBENCH_CAPABILITY_ACTIVE; }));
  auto const iq_instrument = rfbench::Instrument::open("sim:iq");
  ASSERT_TRUE(iq_instrument.has_value());
  auto const iq_instances = iq_instrument->capabilities();
  ASSERT_TRUE(iq_instances.has_value());
  EXPECT_EQ(instance_names(*iq_instances),
            (std::vector<std::string>{"iq.v1#0 rx0", "device_settings.v1#0 settings", "spectrum.v1#0 spectrum from IQ"}));
}

TEST(Instrument, RefusesADriverThatEnumeratesAnInstanceTwice) {
  auto const opened = rfbench::Instrument::open("dup:x");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().status, RFBENCH_ERROR_INTERNAL);
  EXPECT_NE(opened.error().message.find("twice"), std::string::npos) << opened.error().message;
}

TEST(Instrument, RefusesADriverThatEnumeratesAnInstanceWithoutAName) {
  auto const opened = rfbench::Instrument::open("unnamed:x");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().status, RFBENCH_ERROR_INTERNAL);
}

TEST(Instrument, RefusesADriverThatLeavesOutAFunctionAndClosesTheInstrument) {
  auto const opened = rfbench::Instrument::open("incomplete:x");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().status, RFBENCH_ERROR_INTERNAL);
  EXPECT_EQ(incomplete_closes, 1) << "the opened instrument is closed, its device is not left claimed";
}

TEST(Instrument, AddressesCapabilitiesByInstance) {
  auto const instrument = open_sim();
  EXPECT_TRUE(instrument.spectrum(0).has_value());
  EXPECT_FALSE(instrument.spectrum(1).has_value());
  EXPECT_FALSE(instrument.iq(0).has_value());
  auto const iq_instrument = rfbench::Instrument::open("sim:iq");
  ASSERT_TRUE(iq_instrument.has_value());
  EXPECT_TRUE(iq_instrument->iq(0).has_value());
  EXPECT_FALSE(iq_instrument->iq(1).has_value());
  EXPECT_TRUE(iq_instrument->device_settings(0).has_value());
}

TEST(Instrument, TwoInstancesOfOneClassKeepTheirOwnSettings) {
  auto const instrument = rfbench::Instrument::open("sim:dual");
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const instances = instrument->capabilities();
  ASSERT_TRUE(instances.has_value());
  EXPECT_EQ(instance_names(*instances), (std::vector<std::string>{"signal_source.v1#0 port1", "signal_source.v1#1 port2"}));
  auto const first = instrument->signal_source(0);
  auto const second = instrument->signal_source(1);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  auto request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  request.frequency_hz = 433e6;
  request.level_dbm = -20.0;
  request.output_on = true;
  auto const applied_first = first->configure(request);
  ASSERT_TRUE(applied_first.has_value()) << applied_first.error().message;
  request.frequency_hz = 868e6;
  request.level_dbm = -50.0;
  request.output_on = false;
  auto const applied_second = second->configure(request);
  ASSERT_TRUE(applied_second.has_value()) << applied_second.error().message;
  auto const read_first = first->settings();
  auto const read_second = second->settings();
  ASSERT_TRUE(read_first.has_value());
  ASSERT_TRUE(read_second.has_value());
  EXPECT_EQ(read_first->frequency_hz, 433e6);
  EXPECT_EQ(read_first->level_dbm, -20.0);
  EXPECT_TRUE(read_first->output_on);
  EXPECT_EQ(read_second->frequency_hz, 868e6) << "the second instance answered with its own settings";
  EXPECT_EQ(read_second->level_dbm, -50.0);
  EXPECT_FALSE(read_second->output_on);
  ASSERT_TRUE(instrument->outputs_off().has_value());
  EXPECT_FALSE(first->settings()->output_on) << "one outputs_off switches both instances";
  EXPECT_FALSE(second->settings()->output_on);
}

TEST(Enums, UnknownValuesOfResultsBecomeUnknown) {
  auto const instrument = rfbench::Instrument::open("bad:x");
  ASSERT_TRUE(instrument.has_value());
  auto const spectrum = *instrument->spectrum();
  auto const limits = spectrum.limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.unit, RFBENCH_UNIT_UNKNOWN);
  auto const applied = spectrum.configure(range(1e9, 1e6));
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->detector, RFBENCH_DETECTOR_UNKNOWN);
  EXPECT_EQ(applied->trace_mode, RFBENCH_TRACE_UNKNOWN);
  EXPECT_EQ(applied->trigger.source, RFBENCH_TRIGGER_SOURCE_UNKNOWN);
  EXPECT_EQ(applied->frequency_reference, RFBENCH_REFERENCE_UNKNOWN);
  auto const trace = spectrum.acquire(std::chrono::seconds{1});
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_UNKNOWN);
  EXPECT_EQ(trace->header.calibration, RFBENCH_CALIBRATION_UNKNOWN);
  EXPECT_EQ(trace->header.time.source, RFBENCH_TIME_UNKNOWN);
  EXPECT_EQ(trace->spectrum()->end.source, RFBENCH_TIME_UNKNOWN);
  auto const settings = *instrument->device_settings();
  auto const descriptors = settings.describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 1U);
  EXPECT_EQ(descriptors->front().type, RFBENCH_VALUE_UNKNOWN);
  EXPECT_EQ(settings.get("bad.type")->type, RFBENCH_VALUE_UNKNOWN);
  EXPECT_EQ(settings.set("bad.type", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true})->type, RFBENCH_VALUE_UNKNOWN);
  auto const second = spectrum.limits(); // the same value again: mapped again, logged only once
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->limits.unit, RFBENCH_UNIT_UNKNOWN);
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

// A driver's trigger list is untrusted input: the import keeps the longest head that holds the ABI's promise — at most
// RFBENCH_MAX_IQ_TRIGGERS entries, each below the block's count and above the one before it (review of S5c, finding 11).
TEST(IqTriggers, TheImportKeepsOnlyTheHeadOfTheListThatHoldsItsPromise) {
  std::vector<std::uint64_t> const long_ascending = [] {
    std::vector<std::uint64_t> positions(150);
    std::iota(positions.begin(), positions.end(), 0U);
    return positions;
  }();
  std::vector<std::uint64_t> const first_hundred = [] {
    std::vector<std::uint64_t> positions(100);
    std::iota(positions.begin(), positions.end(), 0U);
    return positions;
  }();
  std::array<std::pair<std::vector<std::uint64_t>, std::vector<std::uint64_t>>, 6> const rows{{
      {{}, {}},                        // the block carries none
      {{5}, {5}},                      // one honest entry
      {{5, 3}, {5}},                   // the copy stops at the first entry that is not above its predecessor
      {{2, 1000}, {2}},                // ... or names no sample of a 1000-sample block (indices go to 999)
      {{7, 7, 9}, {7}},                // a repeat is not ascending either
      {long_ascending, first_hundred}, // the ABI ceiling: the first RFBENCH_MAX_IQ_TRIGGERS of them
  }};
  for(auto const &[given, kept] : rows) {
    RfbenchIqBlock raw{};
    raw.struct_size = sizeof(raw);
    raw.count = 1000;
    raw.trigger_samples = given.empty() ? nullptr : given.data();
    raw.trigger_count = static_cast<std::uint32_t>(given.size());
    EXPECT_EQ(rfbench::import_trigger_samples(raw), kept) << "given " << given.size() << " positions";
  }
}
