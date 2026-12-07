// The SoapySDR driver's module on every SoapySDR device present, one device open at a time (the LibreSDR is found twice, over USB and
// Ethernet), with RFBENCH_HARDWARE=1. Each test prints what it measured.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <gtest/gtest.h>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/iq_spectrum.hpp"
#include "rfbench/markers.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr double center_hz = 100e6;
constexpr double rate_tolerance = 0.05; // of the samples counted against the sample rate over a second

class SoapyHardware : public testing::Test {
protected:
  void SetUp() override {
    char const *const enabled = std::getenv("RFBENCH_HARDWARE");
    if(enabled == nullptr || std::string{enabled} != "1") {
      GTEST_SKIP() << "set RFBENCH_HARDWARE=1 to run the tests on SoapySDR devices";
    }
    static auto const loaded = rfbench::load_plugin(RFBENCH_SOAPYSDR_PLUGIN_PATH); // once for every test of the process
    ASSERT_TRUE(loaded.has_value()) << loaded.error();
    for(rfbench::DeviceInfo const &device : rfbench::discover()) {
      if(device.driver == "soapy") {
        addresses.push_back(device.address);
      }
    }
    if(addresses.empty()) {
      GTEST_SKIP() << "no SoapySDR device was discovered";
    }
  }

  std::vector<std::string> addresses;
};

/**
 * Makes a request for a center frequency.
 *
 * @param frequency_hz the center
 *
 * @return the settings
 */
[[nodiscard]] RfbenchIqSettings tuned(double frequency_hz) {
  RfbenchIqSettings settings = rfbench::make_iq_settings();
  settings.center_hz = frequency_hz;
  settings.fields = RFBENCH_IQ_FREQUENCY;
  return settings;
}

// What a stretch of reading delivered.
struct Reading {
  std::uint64_t samples = 0; // after the first block
  std::uint64_t gaps = 0;
  bool contiguous = true; // every first_sample follows the block before, apart from gaps
  double power_dbfs = 0.0;
  double seconds = 0.0; // from the first block to the last
};

/**
 * Reads for a while and counts.
 *
 * @param iq the started capability
 * @param generation the generation every block must have
 * @param duration how long to read
 *
 * @return the counts
 */
[[nodiscard]] Reading read_for(rfbench::Iq const &iq, std::uint64_t generation, Clock::duration duration) {
  Reading reading;
  rfbench::BufferPool pool{1U << 20U}; // the reader holds one block at a time, so one 64 KiB block and room to spare
  constexpr std::size_t block_bytes = (1U << 16U) * sizeof(std::complex<float>);
  std::optional<Clock::time_point> first;
  std::uint64_t next = 0;
  double power = 0.0;
  Clock::time_point const end = Clock::now() + duration;
  while(Clock::now() < end) {
    auto memory = pool.try_acquire(block_bytes);
    if(!static_cast<bool>(memory)) {
      ADD_FAILURE() << "the pool must hold one block";
      break;
    }
    auto const block = iq.read(1s, std::move(memory));
    if(!block.has_value()) {
      ADD_FAILURE() << "read: " << block.error().message;
      break;
    }
    auto const samples = block->channel<std::complex<float>>(0);
    EXPECT_EQ(block->header.settings_generation, generation);
    reading.gaps += (block->header.flags & RFBENCH_RESULT_GAP) != 0 ? 1U : 0U;
    reading.contiguous = reading.contiguous && (!first.has_value() || block->first_sample == next || (block->header.flags & RFBENCH_RESULT_GAP) != 0);
    next = block->first_sample + block->data.count;
    for(std::size_t index = 0; index < samples.size(); ++index) {
      power += std::norm(samples[index]);
    }
    if(!first.has_value()) {
      first = Clock::now();
      continue;
    }
    reading.samples += block->data.count;
    reading.seconds = std::chrono::duration<double>(Clock::now() - *first).count();
    reading.power_dbfs = 10.0 * std::log10(power / static_cast<double>(reading.samples));
  }
  return reading;
}

/**
 * Reads blocks of a pool in a thread and remembers each block's settings generation and first sample, for the tests that watch the
 * reading across a change and check it afterwards.
 *
 * @param iq the started capability
 * @param done the flag that ends the thread
 * @param stamps where the thread records what it read
 */
void stamp_reads(rfbench::Iq const &iq, std::atomic<bool> const &done, std::vector<std::pair<std::uint64_t, std::uint64_t>> &stamps) {
  rfbench::BufferPool pool{1U << 20U};
  constexpr std::size_t block_bytes = (1U << 14U) * sizeof(std::complex<float>);
  while(!done) {
    auto memory = pool.try_acquire(block_bytes);
    ASSERT_TRUE(static_cast<bool>(memory)) << "the pool must hold one block";
    auto const block = iq.read(1s, std::move(memory));
    if(!block.has_value()) {
      ADD_FAILURE() << "read: " << block.error().message;
      return;
    }
    stamps.emplace_back(block->header.settings_generation, block->first_sample);
  }
}

} // namespace

TEST_F(SoapyHardware, OpensEveryDeviceAndReportsItsLimits) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const identity = instrument->identity();
    ASSERT_TRUE(identity.has_value());
    // a device with a transmit channel of this number also offers the signal source; the engine adds the spectrum from IQ last
    std::vector<std::string> expected{"iq.v1"};
    if(instrument->signal_source().has_value()) {
      expected.emplace_back("signal_source.v1");
    }
    expected.insert(expected.end(), {"device_settings.v1", "spectrum.v1"});
    EXPECT_EQ(identity->capabilities, expected);
    EXPECT_EQ(identity->active_capabilities, expected) << "the directions work together; the device has no modes";
    EXPECT_TRUE(instrument->has_outputs());
    auto const limits = instrument->iq()->limits();
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->fields & (RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_GAIN),
              RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_GAIN);
    EXPECT_LE(limits->frequency_hz.min, center_hz);
    EXPECT_GE(limits->frequency_hz.max, center_hz);
    fmt::println("{}: {} {} {} firmware '{}', {:.0f}-{:.0f} MHz, {:.3f}-{:.3f} MS/s, gain {}-{} dB", address, identity->vendor, identity->model,
                 identity->serial, identity->firmware, limits->frequency_hz.min / 1e6, limits->frequency_hz.max / 1e6,
                 limits->sample_rate_hz.min / 1e6, limits->sample_rate_hz.max / 1e6, limits->gain_db.min, limits->gain_db.max);
  }
}

TEST_F(SoapyHardware, ListsSetsAndReadsBackTheGainAndTheAntenna) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const iq = *instrument->iq();
    auto const device = instrument->device_settings();
    ASSERT_TRUE(device.has_value());
    auto const descriptors = device->describe();
    ASSERT_TRUE(descriptors.has_value()) << descriptors.error().message;
    std::string names;
    for(rfbench::SettingDescriptor const &descriptor : *descriptors) {
      names += (names.empty() ? "" : ", ") + descriptor.name;
      EXPECT_TRUE(descriptor.name.starts_with("soapy.")) << descriptor.name;
      EXPECT_EQ(descriptor.name.find("tx"), std::string::npos) << "no transmit setting: " << descriptor.name;
      EXPECT_EQ(descriptor.name.find("_CONFIG"), std::string::npos) << "a setting that takes a file path: " << descriptor.name;
      EXPECT_EQ(descriptor.flags & RFBENCH_SETTING_OUTPUT, 0U) << descriptor.name;
      if(descriptor.type == RFBENCH_VALUE_CHOICE) {
        EXPECT_FALSE(descriptor.choices.empty()) << descriptor.name;
      }
    }
    fmt::println("{}: {} device settings: {}", address, descriptors->size(), names);
    auto const find = [&](std::string const &name) { return std::ranges::find(*descriptors, name, &rfbench::SettingDescriptor::name); };
    // every setting the device lists reads back, whatever its type
    for(rfbench::SettingDescriptor const &descriptor : *descriptors) {
      auto const value = device->get(descriptor.name);
      EXPECT_TRUE(value.has_value()) << descriptor.name << ": " << (value.has_value() ? "" : value.error().message);
    }
    // the gain: set another value, read it back through the setting and through the IQ settings, and restore it
    auto const gain = find("soapy.gain_db");
    ASSERT_NE(gain, descriptors->end());
    double const before = device->get("soapy.gain_db")->number;
    double const target = before > gain->range.min + 15.0 ? before - 10.0 : before + 10.0;
    auto const generation = iq.settings()->settings_generation;
    auto const set = device->set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = target});
    ASSERT_TRUE(set.has_value()) << set.error().message;
    EXPECT_NEAR(set->number, target, 1.5);
    EXPECT_EQ(device->get("soapy.gain_db")->number, set->number);
    auto const changed = iq.settings();
    EXPECT_NE(changed->settings_generation, generation);
    EXPECT_EQ(changed->gain_db, set->number);
    fmt::println("{}: gain {:.1f} dB requested {:.1f}, took {:.1f}", address, before, target, set->number);
    for(rfbench::SettingDescriptor const &descriptor : *descriptors) {
      if(descriptor.name.starts_with("soapy.gain_") && descriptor.name != "soapy.gain_db" && descriptor.name != "soapy.gain_auto") {
        fmt::println("{}: {} = {:.1f} dB", address, descriptor.name, device->get(descriptor.name)->number);
      }
    }
    ASSERT_TRUE(device->set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = before}).has_value());
    EXPECT_FALSE(device->set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = gain->range.max + 1.0}).has_value());
    EXPECT_FALSE(device->set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true}).has_value());
    EXPECT_EQ(device->get("soapy.nothing").error().status, RFBENCH_ERROR_UNSUPPORTED);
    // the antenna: setting the current port changes nothing, another receive port takes over, and the first one comes back
    auto const antenna = find("soapy.antenna");
    ASSERT_NE(antenna, descriptors->end());
    std::string const port = device->get("soapy.antenna")->text;
    auto const same_generation = iq.settings()->settings_generation;
    EXPECT_EQ(device->set("soapy.antenna", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = port})->text, port);
    EXPECT_EQ(iq.settings()->settings_generation, same_generation);
    auto const other = std::ranges::find_if(antenna->choices, [&](std::string const &choice) {
      return choice != port && choice != "NONE" && !choice.starts_with("LB"); // loopbacks and the disconnected port are not receive ports
    });
    if(other != antenna->choices.end()) {
      auto const moved = device->set("soapy.antenna", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = *other});
      ASSERT_TRUE(moved.has_value()) << moved.error().message;
      EXPECT_EQ(moved->text, *other);
      EXPECT_NE(iq.settings()->settings_generation, same_generation);
      auto const retuned = iq.configure(tuned(center_hz + 1e6));
      ASSERT_TRUE(retuned.has_value());
      EXPECT_EQ(device->get("soapy.antenna")->text, *other) << "a retune keeps the port that was set";
      ASSERT_TRUE(device->set("soapy.antenna", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = port}).has_value());
      fmt::println("{}: antenna {} -> {} -> {}", address, port, *other, device->get("soapy.antenna")->text);
    }
    EXPECT_FALSE(device->set("soapy.antenna", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "TX1"}).has_value());
  }
}

TEST_F(SoapyHardware, AGainChangeWhileReadingRestartsTheStreamAndRaisesTheNoise) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const iq = *instrument->iq();
    auto const device = *instrument->device_settings();
    ASSERT_TRUE(iq.configure(tuned(center_hz)).has_value());
    double const before = device.get("soapy.gain_db")->number;
    ASSERT_TRUE(device.set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = before}).has_value());
    ASSERT_TRUE(iq.start().has_value());
    auto const low = iq.settings();
    Reading const quiet = read_for(iq, low->settings_generation, 500ms);
    std::atomic<bool> done = false;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> stamps; // generation and first sample of every block
    std::thread acquisition{[&] { stamp_reads(iq, done, stamps); }};
    std::this_thread::sleep_for(200ms);
    auto const set = device.set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = before + 10.0});
    std::this_thread::sleep_for(200ms);
    done = true;
    acquisition.join();
    ASSERT_TRUE(set.has_value()) << set.error().message;
    auto const high = iq.settings();
    EXPECT_NE(high->settings_generation, low->settings_generation);
    ASSERT_FALSE(stamps.empty());
    EXPECT_TRUE(std::ranges::is_sorted(stamps, {}, &std::pair<std::uint64_t, std::uint64_t>::first));
    EXPECT_EQ(stamps.back().first, high->settings_generation);
    Reading const loud = read_for(iq, high->settings_generation, 500ms);
    iq.stop();
    ASSERT_TRUE(device.set("soapy.gain_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = before}).has_value());
    fmt::println("{}: gain {:.1f} -> {:.1f} dB: power {:.1f} -> {:.1f} dBFS ({:+.1f} dB)", address, low->gain_db, high->gain_db, quiet.power_dbfs,
                 loud.power_dbfs, loud.power_dbfs - quiet.power_dbfs);
    EXPECT_GT(loud.power_dbfs, quiet.power_dbfs + 3.0);
  }
}

TEST_F(SoapyHardware, ReadsASecondAtTheProfileRate) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const iq = *instrument->iq();
    auto const initial = iq.settings();
    ASSERT_TRUE(initial.has_value());
    auto const away = iq.configure(tuned(center_hz + 1e6));
    ASSERT_TRUE(away.has_value()) << away.error().message;
    auto const applied = iq.configure(tuned(center_hz));
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_NE(away->settings_generation, initial->settings_generation);
    EXPECT_NE(applied->settings_generation, away->settings_generation);
    EXPECT_NEAR(applied->center_hz, center_hz, 10.0);
    ASSERT_TRUE(iq.start().has_value());
    Reading const reading = read_for(iq, applied->settings_generation, 1s);
    iq.stop();
    double const expected = applied->sample_rate_hz * reading.seconds;
    fmt::println("{}: {:.3f} MS/s, gain {:.1f} dB: {} samples in {:.3f} s ({:+.2f} %), power at {:.0f} MHz {:.1f} dBFS, {} overflows", address,
                 applied->sample_rate_hz / 1e6, applied->gain_db, reading.samples, reading.seconds,
                 100.0 * (static_cast<double>(reading.samples) / expected - 1.0), center_hz / 1e6, reading.power_dbfs, reading.gaps);
    EXPECT_NEAR(static_cast<double>(reading.samples), expected, expected * rate_tolerance);
    EXPECT_TRUE(reading.contiguous);
    EXPECT_GT(reading.power_dbfs, -100.0);
    EXPECT_LT(reading.power_dbfs, 0.0);
  }
}

TEST_F(SoapyHardware, ConfigureWhileReadingStartsANewGeneration) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const iq = *instrument->iq();
    ASSERT_TRUE(iq.configure(tuned(center_hz)).has_value());
    ASSERT_TRUE(iq.start().has_value());
    std::atomic<bool> done = false;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> stamps; // generation and first sample of every block
    std::thread acquisition{[&] { stamp_reads(iq, done, stamps); }};
    std::vector<std::uint64_t> generations;
    std::chrono::duration<double, std::milli> longest{};
    for(double const frequency_hz : {center_hz + 5e6, center_hz + 10e6, center_hz}) {
      std::this_thread::sleep_for(200ms);
      auto const start = Clock::now();
      auto const applied = iq.configure(tuned(frequency_hz));
      longest = std::max<std::chrono::duration<double, std::milli>>(longest, Clock::now() - start);
      ASSERT_TRUE(applied.has_value()) << applied.error().message;
      generations.push_back(applied->settings_generation);
    }
    std::this_thread::sleep_for(200ms);
    done = true;
    acquisition.join();
    iq.stop();
    ASSERT_FALSE(stamps.empty());
    EXPECT_TRUE(std::ranges::is_sorted(stamps, {}, &std::pair<std::uint64_t, std::uint64_t>::first));
    EXPECT_EQ(stamps.back().first, generations.back());
    EXPECT_TRUE(std::ranges::is_sorted(stamps, {}, &std::pair<std::uint64_t, std::uint64_t>::second));
    fmt::println("{}: {} blocks over 3 retunes while reading, the longest configure {:.0f} ms", address, stamps.size(), longest.count());
  }
}

TEST_F(SoapyHardware, AbortAndStopEndABlockingRead) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const iq = *instrument->iq();
    auto const limits = iq.limits();
    ASSERT_TRUE(limits.has_value());
    ASSERT_TRUE(iq.start().has_value());
    // a read waits while a configure restarts the stream at another rate; abort ends that wait
    std::atomic<bool> configuring = false;
    std::atomic<RfbenchStatus> ended = RFBENCH_OK;
    std::atomic<Clock::rep> ended_at = 0;
    std::thread acquisition{[&] {
      std::vector<std::complex<float>> samples(1024);
      while(true) {
        auto const block = iq.read(30s, samples);
        if(!block.has_value()) {
          ended = block.error().status;
          ended_at = Clock::now().time_since_epoch().count();
          return;
        }
      }
    }};
    std::this_thread::sleep_for(100ms);
    RfbenchIqSettings rate = rfbench::make_iq_settings();
    rate.fields = RFBENCH_IQ_SAMPLE_RATE;
    rate.sample_rate_hz = std::max(limits->sample_rate_hz.min, 1e6);
    configuring = true;
    std::thread aborter{[&] { // repeated while a read runs, as the engine does
      while(configuring) {
        instrument->abort();
        std::this_thread::sleep_for(1ms);
      }
    }};
    auto const start = Clock::now();
    auto const applied = iq.configure(rate);
    auto const configured = Clock::now();
    configuring = false;
    aborter.join();
    acquisition.join();
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_EQ(ended.load(), RFBENCH_ERROR_ABORTED);
    double const configure_ms = std::chrono::duration<double, std::milli>(configured - start).count();
    double const read_end_ms = std::chrono::duration<double, std::milli>(Clock::time_point{Clock::duration{ended_at}} - start).count();
    fmt::println("{}: configure {:.0f} ms, the read ended {:.0f} ms after it began", address, configure_ms, read_end_ms);
    EXPECT_LE(read_end_ms, configure_ms + 50.0);

    // stop from the control thread ends a read
    std::atomic<RfbenchStatus> stopped = RFBENCH_OK;
    std::thread reader{[&] {
      std::vector<std::complex<float>> samples(1024);
      while(true) {
        if(auto const block = iq.read(30s, samples); !block.has_value()) {
          stopped = block.error().status;
          return;
        }
      }
    }};
    std::this_thread::sleep_for(200ms);
    iq.stop();
    reader.join();
    EXPECT_TRUE(stopped == RFBENCH_ERROR_ABORTED || stopped == RFBENCH_ERROR_INVALID_ARGUMENT) << stopped.load();
  }
}

TEST_F(SoapyHardware, DiscoveryLeavesAStreamAloneAndADeviceReopens) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    for(int round = 0; round < 2; ++round) {
      auto const instrument = rfbench::Instrument::open(address);
      ASSERT_TRUE(instrument.has_value()) << "round " << round << ": " << instrument.error().message;
      auto const iq = *instrument->iq();
      auto const applied = iq.configure(tuned(center_hz));
      ASSERT_TRUE(applied.has_value());
      ASSERT_TRUE(iq.start().has_value());
      Reading reading;
      std::thread acquisition{[&] { reading = read_for(iq, applied->settings_generation, 2s); }};
      if(round == 0) {
        std::this_thread::sleep_for(300ms);
        auto const devices = rfbench::discover();
        EXPECT_TRUE(std::ranges::contains(devices, address, &rfbench::DeviceInfo::address)) << "an open device is still listed";
      }
      acquisition.join();
      fmt::println("{}: round {}: {} samples in {:.3f} s, {} overflows{}", address, round, reading.samples, reading.seconds, reading.gaps,
                   round == 0 ? " with a discovery meanwhile" : "");
      EXPECT_GT(reading.samples, 0U);
      // the instrument closes with its stream running
    }
  }
}

TEST_F(SoapyHardware, TheSpectrumFromIqStreamsAboutThirtyTracesASecond) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    rfbench::InstrumentControl control{*std::move(instrument)};
    RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
    request.fields = RFBENCH_SPECTRUM_FREQUENCY;
    request.center_hz = center_hz;
    std::promise<std::expected<RfbenchSpectrumSettings, rfbench::Error>> configured;
    control.configure(0, request, [&](auto result) { configured.set_value(std::move(result)); });
    auto const applied = configured.get_future().get();
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    // a lossless queue and a reader thread of the test: the control thread never runs the test's code; the delivery flags ride along
    auto const queue = control.add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
    std::atomic<bool> stop = false;
    std::mutex mutex;
    std::vector<rfbench::Delivery> traces;
    std::thread reader([&] {
      while(!stop) {
        auto const delivery = queue->next(50ms);
        if(delivery.result != nullptr) {
          std::scoped_lock const lock{mutex};
          traces.push_back(delivery);
        }
      }
    });
    std::this_thread::sleep_for(1s); // the stream starts
    std::size_t const before = [&] {
      std::scoped_lock const lock{mutex};
      return traces.size();
    }();
    std::this_thread::sleep_for(3s);
    stop = true;
    reader.join();
    control.remove_subscriber(queue);
    std::size_t const counted = traces.size() - before;
    ASSERT_GT(counted, 0U);
    double const span_hz = applied->span_hz;
    std::size_t gaps = 0;
    for(auto const &delivery : traces) {
      rfbench::Result const &trace = *delivery.result;
      EXPECT_EQ(trace.header.settings_generation, applied->settings_generation);
      EXPECT_EQ(trace.levels().size(), applied->points);
      EXPECT_NEAR(trace.start_hz, applied->center_hz - (span_hz / 2), 1.0);
      EXPECT_EQ(trace.header.unit, RFBENCH_UNIT_DBFS);
      EXPECT_EQ(trace.calibration, RFBENCH_CALIBRATION_RELATIVE);
      EXPECT_TRUE(std::ranges::all_of(trace.levels(), [](float level) { return std::isfinite(level) && level < 10.0F; }));
      gaps += ((trace.header.flags | delivery.flags) & RFBENCH_RESULT_GAP) != 0 ? 1U : 0U;
    }
    double const per_second = static_cast<double>(counted) / 3.0;
    std::string peaks;
    for(rfbench::Peak const &peak : rfbench::find_peaks(*traces.back().result, 8, std::nullopt, 10.0)) {
      peaks += fmt::format(" {:.3f} MHz {:.1f}", peak.frequency_hz / 1e6, peak.level);
    }
    fmt::println("{}: {:.3f} MHz span, {} points: {:.1f} traces/s, {} with gaps; peaks (dBFS):{}", address, span_hz / 1e6, applied->points,
                 per_second, gaps, peaks);
    EXPECT_GE(per_second, 20.0);
    EXPECT_LE(per_second, 35.0);
  }
}

TEST_F(SoapyHardware, TheTransmitterPlaysItsToneIntoTheLoopback) {
  char const *const loopback = std::getenv("RFBENCH_RF_LOOPBACK");
  if(loopback == nullptr || std::string{loopback} != "1") {
    GTEST_SKIP() << "set RFBENCH_RF_LOOPBACK=1 to let the tests put power on the cables";
  }
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const source = instrument->signal_source();
    if(!source.has_value()) {
      fmt::println("{}: no transmit channel, so no signal source", address);
      continue;
    }
    auto const limits = source->limits();
    ASSERT_TRUE(limits.has_value()) << limits.error().message;
    EXPECT_NE(limits->fields & RFBENCH_SOURCE_OUTPUT, 0U);
    ASSERT_TRUE(limits->frequency_hz.min <= center_hz && center_hz <= limits->frequency_hz.max);
    EXPECT_FALSE(source->settings()->output_on) << "opening the instrument leaves the transmitter off";
    if((limits->fields & RFBENCH_SOURCE_LEVEL) == 0) {
      RfbenchSignalSourceSettings request = rfbench::make_source_settings();
      request.fields = RFBENCH_SOURCE_LEVEL;
      request.level_dbm = -20.0;
      EXPECT_EQ(source->configure(request).error().status, RFBENCH_ERROR_UNSUPPORTED) << "no profile fact, no level";
      fmt::println("{}: the profile names no tx_full_scale_dbm, so the source has only frequency and output", address);
      continue;
    }
    fmt::println("{}: source {:.0f}-{:.0f} MHz, {:.1f} to {:.1f} dBm", address, limits->frequency_hz.min / 1e6, limits->frequency_hz.max / 1e6,
                 limits->level_dbm.min, limits->level_dbm.max);
    auto const spectrum = instrument->spectrum(); // the loopback: the instrument hears its own transmit channel
    ASSERT_TRUE(spectrum.has_value());
    RfbenchSpectrumSettings sweep = rfbench::make_spectrum_settings();
    sweep.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_DETECTOR;
    sweep.span_hz = 2e6;
    sweep.points = 201;
    sweep.detector = RFBENCH_DETECTOR_PEAK;
    sweep.center_hz = center_hz;
    ASSERT_TRUE(spectrum->configure(sweep).has_value());
    double const level_dbm = std::max(limits->level_dbm.min, std::min(-10.0, limits->level_dbm.max));

    RfbenchSignalSourceSettings request = rfbench::make_source_settings();
    request.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
    request.frequency_hz = center_hz;
    request.level_dbm = level_dbm;
    request.output_on = true;
    auto const applied = source->configure(request);
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_TRUE(applied->output_on);
    EXPECT_NEAR(applied->frequency_hz, center_hz, 1e3);
    EXPECT_LE(applied->level_dbm, level_dbm + 0.01) << "the gain the device took never plays above the wanted level";
    EXPECT_FALSE(instrument->take_mode_change()) << "transmitting does not change the receive settings' mode";
    auto const tone = spectrum->acquire(60s);
    ASSERT_TRUE(tone.has_value()) << tone.error().message;
    auto const peak = static_cast<std::size_t>(std::ranges::max_element(tone->levels()) - tone->levels().begin());
    double const step_hz = (tone->stop_hz - tone->start_hz) / static_cast<double>(tone->levels().size() - 1);
    EXPECT_NEAR(tone->start_hz + static_cast<double>(peak) * step_hz, center_hz, 1.5 * step_hz) << "the tone is at its frequency, not on the LO";

    // the frequency set while the output is off reaches the device when it comes back on, and the tone moves with it
    ASSERT_TRUE(instrument->outputs_off().has_value());
    EXPECT_FALSE(source->settings()->output_on);
    request = rfbench::make_source_settings();
    request.fields = RFBENCH_SOURCE_FREQUENCY;
    request.frequency_hz = center_hz + 1e6;
    EXPECT_EQ(source->configure(request)->frequency_hz, center_hz + 1e6) << "kept while off";
    request = rfbench::make_source_settings();
    request.fields = RFBENCH_SOURCE_OUTPUT;
    request.output_on = true;
    ASSERT_TRUE(source->configure(request).has_value()) << "switching on without a level takes the kept one";
    auto const moved = spectrum->acquire(60s);
    ASSERT_TRUE(moved.has_value()) << moved.error().message;
    auto const moved_peak = static_cast<std::size_t>(std::ranges::max_element(moved->levels()) - moved->levels().begin());
    EXPECT_NEAR(moved->start_hz + static_cast<double>(moved_peak) * step_hz, center_hz + 1e6, 1.5 * step_hz);
    ASSERT_TRUE(instrument->outputs_off().has_value());
    auto const off = spectrum->acquire(60s);
    ASSERT_TRUE(off.has_value()) << off.error().message;
    fmt::println("{}: tone {:.1f} dBFS at {:.3f} MHz, {} dBFS on its bin with the output off; wanted {:.1f} dBm", address, tone->levels()[peak],
                 center_hz / 1e6, off->levels()[peak], level_dbm);
    EXPECT_GT(static_cast<double>(tone->levels()[peak]), static_cast<double>(off->levels()[peak]) + 3.0);
    // the instrument closes with the transmitter off; nothing here can put power on the connector afterwards
  }
}

namespace {

/**
 * Sweeps a frequency range once on a spectrum from IQ.
 *
 * @param spectrum the spectrum
 * @param start_hz the first point
 * @param stop_hz the last point
 * @param points the points
 * @param rbw_hz the RBW, NaN for the automatic one
 * @param detector the detector
 *
 * @return the trace and the seconds the sweep took, the start of the stream included
 */
[[nodiscard]] std::pair<rfbench::Result, double> sweep(rfbench::Spectrum const &spectrum, double start_hz, double stop_hz, std::uint32_t points,
                                                       double rbw_hz, RfbenchDetector detector) {
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR;
  request.center_hz = (start_hz + stop_hz) / 2;
  request.span_hz = stop_hz - start_hz;
  request.points = points;
  request.rbw_hz = rbw_hz;
  request.rbw_auto = std::isnan(rbw_hz);
  request.detector = detector;
  auto const applied = spectrum.configure(request);
  EXPECT_TRUE(applied.has_value()) << applied.error().message;
  auto const start = Clock::now();
  auto trace = spectrum.acquire(600s);
  double const seconds = std::chrono::duration<double>(Clock::now() - start).count();
  if(!trace.has_value()) {
    ADD_FAILURE() << trace.error().message;
    return {};
  }
  EXPECT_EQ(trace->levels().size(), points);
  EXPECT_TRUE(std::ranges::all_of(trace->levels(), [](float level) { return std::isfinite(level) && level < 10.0F; }));
  return {std::move(*trace), seconds};
}

} // namespace

TEST_F(SoapyHardware, AWideSpanShowsTheFmStationsAtTheirFrequencies) {
  // the strong FM stations here, as the tinySA shows them; 301 points of 100 kHz from 80 to 110 MHz with the RMS detector, which keeps the
  // noise between them smooth; RFBENCH_FM_DEVICES, a comma-separated list of substrings, names the devices to run this on
  constexpr std::array stations_hz{89.4e6, 96.0e6, 99.4e6, 104.1e6};
  char const *const fm_devices = std::getenv("RFBENCH_FM_DEVICES");
  std::vector<std::string> wanted;
  if(fm_devices != nullptr) {
    for(std::string_view text{fm_devices}; !text.empty();) {
      std::string_view const part = text.substr(0, text.find(','));
      text.remove_prefix(std::min(text.size(), part.size() + 1));
      if(!part.empty()) {
        wanted.emplace_back(part);
      }
    }
  }
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    if(!wanted.empty() && std::ranges::none_of(wanted, [&](std::string const &needle) { return address.contains(needle); })) {
      fmt::println("{}: left out by RFBENCH_FM_DEVICES", address);
      continue;
    }
    auto instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const [trace, seconds] = sweep(*instrument->spectrum(), 80e6, 110e6, 301, 50e3, RFBENCH_DETECTOR_RMS);
    if(trace.levels().empty()) {
      continue;
    }
    std::string shown;
    for(rfbench::Peak const &peak : rfbench::find_peaks(trace, 8, std::nullopt, 3.0)) {
      shown += fmt::format(" {:.1f} MHz {:.1f}", peak.frequency_hz / 1e6, peak.level);
    }
    fmt::println("{}: 80-110 MHz in {:.2f} s (samples {:.3f} s); peaks (dBFS):{}", address, seconds,
                 static_cast<double>(trace.end.ns - trace.header.time.ns) / 1e9, shown);
    // a station stands out of its neighborhood (1.5 MHz either side, where the LimeSDR has spurs and steps) within one point of its
    // frequency; the RMS detector over 256 FFTs keeps the noise within about 0.3 dB. The LimeSDR receives the stations 3 to 4 dB above it
    // and 104.1 MHz at most 2 dB, often within its own spurs, so it is not checked there and one more station may stay hidden; the LibreSDR
    // has each more than 20 dB above it
    bool const is_lime = address.contains("driver=lime");
    int hidden = 0;
    for(double const station_hz : stations_hz) {
      auto const point = static_cast<std::ptrdiff_t>(std::lround((station_hz - trace.start_hz) / 100e3));
      std::vector<float> around(trace.levels().begin() + point - 15, trace.levels().begin() + point + 16);
      float const highest = std::max({around[14], around[15], around[16]});
      std::ranges::nth_element(around, around.begin() + 15);
      fmt::println("  {:.1f} MHz: {:.1f} dB above its neighborhood", station_hz / 1e6, highest - around[15]);
      if(is_lime && station_hz == 104.1e6) {
        continue;
      }
      if(highest - around[15] < 1.0F) {
        ++hidden;
        fmt::println("  {:.1f} MHz is hidden", station_hz / 1e6);
      }
    }
    EXPECT_LE(hidden, is_lime ? 1 : 0) << "stations less than 1 dB above their neighborhood";
  }
}

TEST_F(SoapyHardware, ScansFrom70MHzTo6GHz) {
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const limits = instrument->iq()->limits();
    ASSERT_TRUE(limits.has_value());
    double const stop_hz = std::min(6e9, limits->frequency_hz.max); // the LimeSDR-USB tunes up to 3.8 GHz
    auto const [trace, seconds] =
        sweep(*instrument->spectrum(), 70e6, stop_hz, 1001, std::numeric_limits<double>::quiet_NaN(), RFBENCH_DETECTOR_PEAK);
    if(trace.levels().empty()) {
      continue;
    }
    std::string shown;
    for(rfbench::Peak const &peak : rfbench::find_peaks(trace, 8, std::nullopt, 10.0)) {
      shown += fmt::format(" {:.0f} MHz {:.1f}", peak.frequency_hz / 1e6, peak.level);
    }
    fmt::println("{}: 70-{:.0f} MHz, RBW {:.0f} kHz, in {:.1f} s{}; peaks (dBFS):{}", address, stop_hz / 1e6, trace.applied.rbw_hz / 1e3, seconds,
                 (trace.header.flags & RFBENCH_RESULT_GAP) != 0 ? ", samples lost" : "", shown);
    EXPECT_LT(seconds, 900.0) << "segments of half the usable band, so twice the retunes of a plain stitching";
  }
}

TEST_F(SoapyHardware, TheSeamsOfAStitchedSpanAreSmall) {
  // 1.2 to 1.3 GHz, mostly noise, with the RMS detector: the mean levels of the 10 points on either side of each seam
  constexpr std::uint32_t points = 1001;
  for(std::string const &address : addresses) {
    SCOPED_TRACE(address);
    auto instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const limits = instrument->iq()->limits();
    auto const settings = instrument->iq()->settings();
    ASSERT_TRUE(limits.has_value() && settings.has_value());
    auto const [trace, seconds] =
        sweep(*instrument->spectrum(), 1.2e9, 1.3e9, points, std::numeric_limits<double>::quiet_NaN(), RFBENCH_DETECTOR_RMS);
    if(trace.levels().empty()) {
      continue;
    }
    double const step_hz = (trace.stop_hz - trace.start_hz) / (points - 1);
    std::vector<rfbench::Segment> const segments = rfbench::plan_segments(
        trace.start_hz, trace.stop_hz, limits->usable_bandwidth_fraction * settings->sample_rate_hz, 0.0, limits->frequency_hz);
    auto const mean_db = [&](std::ptrdiff_t first) {
      double power = 0.0;
      for(std::ptrdiff_t index = first; index < first + 10; ++index) {
        power += std::pow(10.0, trace.levels()[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(index, 0, points - 1))] / 10.0) / 10;
      }
      return 10.0 * std::log10(power);
    };
    std::vector<double> seams;
    for(std::size_t index = 0; index + 1 < segments.size(); ++index) {
      auto const seam = static_cast<std::ptrdiff_t>(std::lround((segments[index].high_hz - trace.start_hz) / step_hz));
      seams.push_back(std::abs(mean_db(seam) - mean_db(seam - 10)));
    }
    std::ranges::sort(seams);
    fmt::println("{}: {} seams in {:.1f} s, the step at a seam: median {:.2f} dB, largest {:.2f} dB", address, seams.size(), seconds,
                 seams[seams.size() / 2], seams.back());
    EXPECT_LT(seams[seams.size() / 2], 3.0);
  }
}
