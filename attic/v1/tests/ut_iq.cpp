// iq.v1 through both wrappers (driver.hpp in the sim, instrument.hpp here) on the sim's IQ source: a tone at 1 GHz, -30 dBm, full scale at
// the 0 dBm reference level.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <memory>
#include <new>
#include <numbers>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench/result.hpp"

namespace {

using namespace std::chrono_literals;

/**
 * Opens the sim's IQ source.
 *
 * @return the instrument
 */
[[nodiscard]] rfbench::Instrument open_iq() {
  auto instrument = rfbench::Instrument::open("sim:iq");
  EXPECT_TRUE(instrument.has_value());
  return std::move(instrument).value();
}

/**
 * Makes a request for a center frequency and a sample rate.
 *
 * @param center_hz the center
 * @param rate_hz the sample rate
 *
 * @return the settings
 */
[[nodiscard]] RfbenchIqSettings tuned(double center_hz, double rate_hz) {
  RfbenchIqSettings settings = rfbench::make_iq_settings();
  settings.center_hz = center_hz;
  settings.sample_rate_hz = rate_hz;
  settings.fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE;
  return settings;
}

/**
 * Reads blocks until a number of samples is in.
 *
 * @param iq the started capability
 * @param count the samples wanted
 *
 * @return the samples
 */
[[nodiscard]] std::vector<std::complex<float>> read_samples(rfbench::Iq const &iq, std::size_t count) {
  std::vector<std::complex<float>> samples(count);
  std::size_t done = 0;
  while(done < count) {
    auto const block = iq.read(1s, std::span{samples}.subspan(done));
    if(!block.has_value()) {
      ADD_FAILURE() << block.error().message;
      break;
    }
    done += block->count;
  }
  return samples;
}

} // namespace

TEST(Iq, TheSimOffersIqAndTheEngineAddsASpectrum) {
  auto const instrument = open_iq();
  auto const identity = instrument.identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"iq.v1", "device_settings.v1", "spectrum.v1"}));
  EXPECT_TRUE(instrument.spectrum().has_value());
  EXPECT_TRUE(instrument.iq().has_value());
  EXPECT_FALSE(rfbench::Instrument::open("sim:spectrum")->iq().has_value());
}

TEST(Iq, ReportsLimitsAndSettings) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  auto const limits = iq.limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->formats, 1U << RFBENCH_SAMPLES_CF32);
  EXPECT_EQ(limits->fields & RFBENCH_IQ_GAIN, 0U);
  EXPECT_EQ(limits->sample_rate_hz.min, 1.0);
  EXPECT_TRUE(std::isnan(limits->bandwidth_hz.min));
  auto const settings = iq.settings();
  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->settings_generation, 1U);
  EXPECT_EQ(settings->format, RFBENCH_SAMPLES_CF32);
  EXPECT_EQ(settings->sample_rate_hz, 1e6);
}

TEST(Iq, CountsAGenerationOnlyForAChange) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  auto const same = iq.configure(tuned(999.9e6, 1e6));
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->settings_generation, 1U);
  auto const changed = iq.configure(tuned(1e9, 2e6));
  ASSERT_TRUE(changed.has_value());
  EXPECT_EQ(changed->settings_generation, 2U);
  EXPECT_EQ(changed->center_hz, 1e9);
  EXPECT_EQ(changed->sample_rate_hz, 2e6);
}

TEST(Iq, RefusesWhatItCannotDo) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  auto const zero_rate = iq.configure(tuned(1e9, 0.0));
  ASSERT_FALSE(zero_rate.has_value());
  EXPECT_EQ(zero_rate.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(zero_rate.error().field, RFBENCH_IQ_SAMPLE_RATE);
  RfbenchIqSettings gain = rfbench::make_iq_settings();
  gain.fields = RFBENCH_IQ_GAIN;
  gain.gain_db = 10.0;
  EXPECT_EQ(iq.configure(gain).error().status, RFBENCH_ERROR_UNSUPPORTED);
  RfbenchIqSettings format = rfbench::make_iq_settings();
  format.fields = RFBENCH_IQ_FORMAT;
  format.format = RFBENCH_SAMPLES_CI16;
  EXPECT_EQ(iq.configure(format).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(iq.settings()->settings_generation, 1U); // a refused request changes nothing
}

TEST(Iq, ReadsOnlyWhileStarted) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  std::vector<std::complex<float>> samples(16);
  EXPECT_EQ(iq.read(0ns, samples).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  ASSERT_TRUE(iq.start().has_value());
  ASSERT_TRUE(iq.start().has_value()); // starting twice does nothing
  EXPECT_TRUE(iq.read(1s, samples).has_value());
  iq.stop();
  iq.stop();
  EXPECT_EQ(iq.read(0ns, samples).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(Iq, ReadsIntoTheCallersBlockWithoutCopying) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.start().has_value());
  constexpr std::size_t capacity_samples = 64;
  constexpr std::size_t capacity_bytes = capacity_samples * sizeof(std::complex<float>);
  rfbench::ResultBlock block{static_cast<std::byte *>(::operator new(capacity_bytes, std::align_val_t{64})), capacity_bytes,
                             [](void *, std::byte *memory) noexcept { ::operator delete(memory, std::align_val_t{64}); }};
  std::byte *const memory = block.data();
  auto read = iq.read(1s, std::move(block));
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_EQ(read->data.block.data(), memory) << "the consumer sees the samples in the block the driver wrote";
  EXPECT_GT(read->data.count, 0U);
  EXPECT_EQ(read->data.format, RFBENCH_SAMPLES_CF32);
  EXPECT_EQ(read->header.capability_id, RFBENCH_IQ_V1);
  auto const samples = read->channel<std::complex<float>>(0);
  EXPECT_EQ(samples.size(), read->data.count);
}

TEST(Iq, DeliversTheToneAtItsOffsetAndLevel) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(tuned(1e9 - 100e3, 1e6)).has_value());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(4096);
  auto const block = iq.read(1s, samples);
  ASSERT_TRUE(block.has_value());
  EXPECT_EQ(block->first_sample, 0U);
  EXPECT_EQ(block->calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(block->full_scale, 1.0);
  auto const all = read_samples(iq, 20000);
  double power = 0.0;
  std::complex<double> rotation{};
  for(std::size_t index = 0; index < all.size(); ++index) {
    power += std::norm(all[index]);
    if(index > 0) {
      rotation += std::complex<double>{all[index] * std::conj(all[index - 1])};
    }
  }
  EXPECT_NEAR(10.0 * std::log10(power / static_cast<double>(all.size())), -30.0, 0.5);
  EXPECT_NEAR(std::arg(rotation), 2.0 * std::numbers::pi * 100e3 / 1e6, 0.01); // the phase step of +100 kHz
}

TEST(Iq, CountsSamplesOnAndDropsThoseOfOldSettings) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(1000);
  auto const before = iq.read(1s, samples);
  ASSERT_TRUE(before.has_value());
  auto const applied = iq.configure(tuned(2e9, 1e6));
  ASSERT_TRUE(applied.has_value());
  auto const after = iq.read(1s, samples);
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->settings_generation, applied->settings_generation);
  EXPECT_EQ(after->first_sample, before->first_sample + before->count); // counted on across the change, nothing of the old settings
  EXPECT_EQ(after->flags, 0U);
  double power = 0.0;
  for(std::uint32_t index = 0; index < after->count; ++index) {
    power += std::norm(samples[index]);
  }
  EXPECT_LT(10.0 * std::log10(power / after->count), -60.0); // the tone is outside the band now
}

TEST(Iq, ReadsWhileTheControlThreadConfigures) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.start().has_value());
  std::atomic<bool> done = false;
  std::uint64_t last_generation = 0;
  bool ordered = true;
  std::thread acquisition{[&] {
    std::vector<std::complex<float>> samples(512);
    while(!done) {
      auto const block = iq.read(100ms, samples);
      if(block.has_value()) {
        ordered = ordered && block->settings_generation >= last_generation;
        last_generation = block->settings_generation;
      }
    }
  }};
  std::uint64_t generation = 0;
  for(int step = 1; step <= 10; ++step) {
    generation = iq.configure(tuned(1e9 + step * 1e3, 1e6))->settings_generation;
    std::this_thread::sleep_for(5ms);
  }
  std::this_thread::sleep_for(20ms);
  done = true;
  acquisition.join();
  EXPECT_TRUE(ordered);
  EXPECT_EQ(last_generation, generation);
}

TEST(Iq, TimesOutAbortsAndStopsABlockingRead) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(tuned(1e9, 1.0)).has_value()); // the first sample comes after a second
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(16);
  EXPECT_EQ(iq.read(10ms, samples).error().status, RFBENCH_ERROR_TIMEOUT);
  for(bool by_stop : {false, true}) {
    auto const start = std::chrono::steady_clock::now();
    std::thread other{[&] {
      std::this_thread::sleep_for(50ms);
      if(by_stop) {
        iq.stop();
      } else {
        instrument.abort();
      }
    }};
    auto const result = iq.read(10s, samples);
    other.join();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().status, RFBENCH_ERROR_ABORTED);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 900ms);
  }
}

TEST(Iq, ALateReaderSeesAGapAndAJump) {
  auto const instrument = open_iq();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(tuned(1e9, 1000.0)).has_value()); // it keeps a second: 1000 samples
  ASSERT_TRUE(iq.start().has_value());
  std::this_thread::sleep_for(1500ms);
  std::vector<std::complex<float>> samples(10000);
  auto const block = iq.read(1s, samples);
  ASSERT_TRUE(block.has_value());
  EXPECT_EQ(block->flags, RFBENCH_RESULT_GAP);
  EXPECT_GE(block->first_sample, 400U);
  EXPECT_EQ(block->count, 1000U);
}

TEST(Iq, TheDriverTableKeepsToAnOlderBlockSize) {
  auto const all = rfbench::drivers();
  auto const sim = std::ranges::find(all, std::string{"sim"}, &rfbench::DriverInfo::name);
  ASSERT_NE(sim, all.end());
  RfbenchHost const host{
      .struct_size = sizeof(RfbenchHost), .revision = RFBENCH_PLUGIN_ABI_REVISION, .context = nullptr, .log = nullptr, .event = nullptr};
  RfbenchInstrument handle{};
  RfbenchError error{};
  ASSERT_EQ(sim->driver->open(&host, "sim:iq", &handle, &error), RFBENCH_OK);
  RfbenchCapability const instance = handle.ops->capability_ops(handle.self, 0); // the sim's rx0 is the IQ instance
  auto const *const table = static_cast<RfbenchIqV1 const *>(instance.ops);
  ASSERT_NE(table, nullptr);
  ASSERT_NE(instance.self, nullptr);
  ASSERT_EQ(table->start(instance.self, &error), RFBENCH_OK);
  std::vector<std::complex<float>> samples(64);
  RfbenchIqBlock block{};
  block.struct_size = offsetof(RfbenchIqBlock, full_scale); // an engine that knew the block up to settings_generation
  block.samples.data = samples.data();
  block.samples.capacity_bytes = samples.size() * sizeof(std::complex<float>);
  block.samples.channels = 1;
  block.samples.format = RFBENCH_SAMPLES_CF32;
  block.full_scale = -1.0;
  ASSERT_EQ(table->read(instance.self, 1'000'000'000, &block, &error), RFBENCH_OK);
  EXPECT_EQ(block.struct_size, offsetof(RfbenchIqBlock, full_scale));
  EXPECT_GT(block.count, 0U);
  EXPECT_EQ(block.full_scale, -1.0);
  table->stop(instance.self);
  handle.ops->close(handle.self);
}

TEST(Iq, TheResultPrefersThePerChannelScalesAndNamesChannelOne) {
  RfbenchIqChannel const scales[] = {RfbenchIqChannel{.struct_size = sizeof(RfbenchIqChannel), .reserved0 = 0, .full_scale = 2.0},
                                     RfbenchIqChannel{.struct_size = sizeof(RfbenchIqChannel), .reserved0 = 0, .full_scale = 0.5}};
  RfbenchIqChannel const *const info[] = {&scales[0], &scales[1]};
  RfbenchIqBlock block{};
  block.struct_size = sizeof(block);
  block.samples.channels = 2;
  block.samples.format = RFBENCH_SAMPLES_CF32;
  block.count = 8;
  block.full_scale = 1.0; // the scalar disagrees with channel 0 on purpose: the per-channel array wins
  block.channels_info = info;
  auto const result = rfbench::make_iq_result("iq.v1", 0, block, rfbench::ResultBlock{});
  EXPECT_EQ(result.iq()->full_scales, (std::vector<double>{2.0, 0.5}));
  EXPECT_DOUBLE_EQ(result.iq()->full_scale, 2.0) << "the block scalar is channel 0's scale, not the driver's leftover";
}
