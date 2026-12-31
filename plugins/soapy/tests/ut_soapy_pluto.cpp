#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

TEST_F(Soapy, ASoapyPlutoDiscoversTheUsbAndIpAddresses) {
  SoapyDriver driver(fake::pluto_enumerate);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].address, "soapy:driver=plutosdr,uri=usb:3.45.5");
  EXPECT_EQ(found[0].label, "PlutoSDR #0 usb:3.45.5"); // the module's label shows the transport
  EXPECT_TRUE(found[0].serial.empty());
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(found[1].address, "soapy:driver=plutosdr,uri=ip:libre.local");
  EXPECT_EQ(found[1].label, "PlutoSDR #0 ip:libre.local");
  EXPECT_TRUE(found[1].serial.empty());
  EXPECT_FALSE(found[1].in_use);
}

TEST_F(Soapy, ASoapyPlutoDiscoveryMakesNoDevice) {
  SoapyDriver driver(fake::pluto_enumerate);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  // Discovery never makes a device.
  EXPECT_EQ(fake::pluto_enumerated(), (std::vector<std::string>{"lime", "plutosdr", "rtlsdr", "hackrf", "airspy", "airspyhf", "bladerf", "uhd"}))
      << "discovery did not walk the list";
  EXPECT_TRUE(fake::fake().calls().empty()) << "discovery touched a device";
  EXPECT_EQ(fake::fake().setup_count, 0);
}

// The module's own buffers, four queued and one in hand, still hold the old LO and gain.
TEST_F(Soapy, ASoapyAPlutoWriteInARunDropsWhatItsOwnBuffersHold) {
  fake::fake().set_pluto();
  fake::fake().no_stream_time = true;
  fake::fake().tone_amplitude = 0;
  fake::fake().noise_sigma = 1e-4;
  open("plutosdr");
  acquire_trace_until(1);
  double const rate = real(values(), "rf.sample_rate");
  fake::fake().stale_flight = 5 * std::bit_ceil(static_cast<std::size_t>(rate / 60));
  (void)written({{Id{"sweep.center"}, Value{110e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), rate);
  acquire_trace_until(probe.trace_frames() + 1);
  EXPECT_LT(std::ranges::max(probe.last_trace_points()), -60.0F) << "the first frame after a retune";
}

TEST_F(Soapy, ASoapyPlutoBuildsTheSchemaFromItsRanges) {
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "ADALM-PLUTO"); // no "name" key and no serial, so the hardware key stands
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  ASSERT_EQ(rate->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 521000); // not the module's 25e6 / 384: below it the FPGA would divide
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 61440000);
  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  EXPECT_EQ(bandwidth->ranges.size(), 11U) << "the module's discrete bandwidth list is not the schema's ranges";
  EXPECT_DOUBLE_EQ(bandwidth->ranges.front().min, 0.2e6);
  EXPECT_DOUBLE_EQ(bandwidth->ranges.back().max, 10e6);
  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 73);
  EXPECT_NE(find_param(schema, "gain.pga"), nullptr) << "the single PGA element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 1U);
  EXPECT_EQ(antenna->choices[0].id, "a_balanced");
  EXPECT_EQ(antenna->choices[0].label, "A_BALANCED");
  EXPECT_EQ(find_param(schema, "receiver"), nullptr) << "the module exposes one channel";
}

// The plutosdr's link sustains 8 MS/s.
TEST_F(Soapy, ASoapyPlutoKeepsAWideRbwWithinItsSustainedRate) {
  fake::fake().set_pluto();
  open("plutosdr");
  auto const report = written({{Id{"sweep.span"}, Value{0.0}}, {Id{"rbw"}, Value{300e3}}});
  auto const rbw = std::ranges::find_if(report.results, [](WriteResult const &result) { return result.id == "rbw"; });
  ASSERT_NE(rbw, report.results.end());
  EXPECT_EQ(rbw->outcome, Outcome::coerced);
  EXPECT_LE(real(values(), "rf.sample_rate"), 8e6);
}

TEST_F(Soapy, ASoapyPlutoMakesNoTransmitCall) {
  fake::fake().set_pluto();
  open("plutosdr");
  Values const changes{{Id{"sweep.center"}, Value{200e6}},
                       {Id{"sweep.span"}, Value{4e6}},
                       {Id{"rbw"}, Value{20e3}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.pga"}, Value{25.0}},
                       {Id{"antenna"}, Value{std::string{"a_balanced"}}},
                       {Id{"trace.window"}, Value{std::string{"hann"}}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_EQ(fake::fake().tx_writes(), (std::vector<std::string>{"set_gain_element", "setup_stream", "close_stream"}))
      << "a transmit call without the output switched on";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal";
}

TEST_F(Soapy, ASoapyPlutoConvertsCs16BlocksToFullScaleComplexFloats) {
  fake::fake().set_pluto();
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  std::int64_t const fft_size = std::get<std::int64_t>(*find(values(), "trace.fft_size"));
  acquire_until(2); // the first acquire set up the stream
  EXPECT_EQ(fake::fake().last_setup_format, "CS16");
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 1U);
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frames[0].channels[0].data);
  ASSERT_NE(samples, nullptr);
  ASSERT_EQ(samples->size(), static_cast<std::size_t>(fft_size));
  // the plugin divides by the 2048 full scale
  for(std::complex<float> const &sample : *samples) {
    EXPECT_NEAR(std::abs(sample), 1.0F, 0.01F) << "a CS16 block was not converted to full-scale complex floats";
  }
}

TEST_F(Soapy, ACs16BlockAtTheModuleFullScaleCarriesOverload) {
  // 1.0 reaches the 0.99 clip threshold.
  fake::fake().set_pluto();
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  acquire_until(2);
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 1U);
  EXPECT_TRUE(frames[0].overload);
}

} // namespace
