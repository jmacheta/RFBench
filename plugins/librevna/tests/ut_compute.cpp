// The computations the plugin makes from the raw packets, against hand-computed numbers from the GUI's formulas. The
// fake device the other unit tests use is scripted from the document, not recorded; no hardware is touched here.

#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "compute.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;
using fake_detail::put;

// A crafted VNADatapoint payload: the head, then the three arrays of equal length (FW Protocol.hpp:48).
std::vector<std::uint8_t> datapoint_payload(std::int64_t frequency, std::int16_t cdbm, std::uint16_t point,
                                            std::vector<std::complex<float>> const &values, std::vector<std::uint8_t> const &descrs) {
  std::vector<std::uint8_t> payload;
  put<std::int64_t>(payload, frequency);
  put<std::int16_t>(payload, cdbm);
  put<std::uint16_t>(payload, point);
  for(auto const &value : values) {
    put<float>(payload, value.real());
  }
  for(auto const &value : values) {
    put<float>(payload, value.imag());
  }
  payload.insert(payload.end(), descrs.begin(), descrs.end());
  return payload;
}

// The description byte of a stage and source mask, as the firmware builds it (FW Protocol.hpp:43).
std::uint8_t descr_of(std::uint8_t stage, std::uint8_t mask) {
  return static_cast<std::uint8_t>((static_cast<unsigned>(stage) << 5U) | static_cast<unsigned>(mask));
}

TEST(LibreVna, ASParametersComeOutOfTheReceiverValuesAsTheGuiComputesThem) {
  // The forward layout of hardware 1: one stage, the port 1, port 2 and reference value, the reference carrying all
  // the port bits (0x13, FW VNA.cpp:377). Hand-computed: S11 = P1/REF, S21 = P2/REF, exactly as the GUI assembles them
  // (GUI librevnadriver.cpp:764).
  auto const forward =
      datapoint_payload(450000000, -3000, 3, {{0.5F, 0.1F}, {0.25F, -0.2F}, {2.0F, 0.0F}}, {descr_of(0, 0x01), descr_of(0, 0x02), descr_of(0, 0x13)});
  auto const forward_point = parse_vna_datapoint(forward);
  ASSERT_TRUE(forward_point.has_value());
  auto const forward_values = sparameters_of(forward_point.value(), excited_ports("forward"));
  ASSERT_EQ(forward_values.size(), 2U);
  EXPECT_DOUBLE_EQ(forward_values.at(0).real(), 0.25);                       // 0.5 / 2
  EXPECT_DOUBLE_EQ(forward_values.at(0).imag(), static_cast<double>(0.05F)); // 0.1 / 2, the receiver values are float
  EXPECT_DOUBLE_EQ(forward_values.at(1).real(), 0.125);
  EXPECT_DOUBLE_EQ(forward_values.at(1).imag(), static_cast<double>(-0.1F));

  // The full layout: two stages, port 1 in stage 0 and port 2 in stage 1 (GUI librevnadriver.cpp:490); each stage
  // carries its own reference, so S12 and S22 come out of stage 1.
  auto const full =
      datapoint_payload(450000000, -3000, 3, {{0.5F, 0.0F}, {0.25F, 0.0F}, {2.0F, 0.0F}, {0.125F, 0.0F}, {0.5F, 0.0F}, {4.0F, 0.0F}},
                        {descr_of(0, 0x01), descr_of(0, 0x02), descr_of(0, 0x13), descr_of(1, 0x01), descr_of(1, 0x02), descr_of(1, 0x13)});
  auto const full_point = parse_vna_datapoint(full);
  ASSERT_TRUE(full_point.has_value());
  auto const full_values = sparameters_of(full_point.value(), excited_ports("full"));
  ASSERT_EQ(full_values.size(), 4U);
  EXPECT_DOUBLE_EQ(full_values.at(0).real(), 0.25);    // S11: stage 0
  EXPECT_DOUBLE_EQ(full_values.at(1).real(), 0.125);   // S21: stage 0
  EXPECT_DOUBLE_EQ(full_values.at(2).real(), 0.03125); // S12: stage 1, 0.125 / 4
  EXPECT_DOUBLE_EQ(full_values.at(3).real(), 0.125);   // S22: stage 1, 0.5 / 4

  // Reverse: one stage, driven by port 2, whose reference (here with port 2's bit alone) gives S12 and S22.
  auto const reverse =
      datapoint_payload(450000000, -3000, 3, {{0.5F, 0.0F}, {0.25F, 0.0F}, {2.0F, 0.0F}}, {descr_of(0, 0x01), descr_of(0, 0x02), descr_of(0, 0x12)});
  auto const reverse_point = parse_vna_datapoint(reverse);
  ASSERT_TRUE(reverse_point.has_value());
  auto const reverse_values = sparameters_of(reverse_point.value(), excited_ports("reverse"));
  ASSERT_EQ(reverse_values.size(), 2U);
  EXPECT_DOUBLE_EQ(reverse_values.at(0).real(), 0.25);  // S12
  EXPECT_DOUBLE_EQ(reverse_values.at(1).real(), 0.125); // S22

  // A value the lookup cannot find is NaN, as the GUI's returns it (FW Protocol.hpp:96).
  auto const bare = datapoint_payload(450000000, -3000, 3, {{0.5F, 0.0F}}, {descr_of(0, 0x01)});
  auto const bare_point = parse_vna_datapoint(bare);
  ASSERT_TRUE(bare_point.has_value());
  auto const bare_values = sparameters_of(bare_point.value(), excited_ports("forward"));
  ASSERT_EQ(bare_values.size(), 2U);
  EXPECT_TRUE(std::isnan(bare_values.at(0).real()));
  EXPECT_TRUE(std::isnan(bare_values.at(1).real()));
}

TEST(LibreVna, ASaLevelsAreDbmOfTheLinearLevel) {
  // The device's float is a voltage where 1.0 = 0 dBm (GUI devicedriver.h:390) and the display is 20·log10 of it
  // (GUI util.h:30).
  EXPECT_FLOAT_EQ(to_dbm(1.0F), 0.0F);
  EXPECT_FLOAT_EQ(to_dbm(0.5F), -6.0205999F);
  EXPECT_FLOAT_EQ(to_dbm(0.01F), -40.0F);
  EXPECT_FLOAT_EQ(to_dbm(2.0F), 6.0205999F);
  // Zero and less: −∞ and NaN, as the GUI's formula gives; not clamped.
  EXPECT_TRUE(std::isinf(to_dbm(0.0F)));
  EXPECT_LT(to_dbm(0.0F), 0.0F);
  EXPECT_TRUE(std::isnan(to_dbm(-1.0F)));
}

TEST(LibreVna, AAveragingMeansThePasses) {
  // The mean of the passes that arrived per point; a point no pass carried is NaN.
  std::vector<double> const sums{3.0, 0.0, 8.0};
  std::vector<std::uint32_t> const counts{3, 0, 2};
  auto const means = mean_per_point(sums, counts);
  ASSERT_EQ(means.size(), 3U);
  EXPECT_DOUBLE_EQ(means.at(0), 1.0);
  EXPECT_TRUE(std::isnan(means.at(1)));
  EXPECT_DOUBLE_EQ(means.at(2), 4.0);

  std::vector<std::vector<std::complex<double>>> channel_sums{{
      {2.0, 0.0},
      {0.0, 0.0},
      {4.0, 2.0},
  }};
  auto const complex_means = mean_complex(channel_sums, counts);
  ASSERT_EQ(complex_means.size(), 1U);
  ASSERT_EQ(complex_means.at(0).size(), 3U);
  EXPECT_DOUBLE_EQ(complex_means.at(0).at(0).real(), 2.0 / 3.0);
  EXPECT_DOUBLE_EQ(complex_means.at(0).at(0).imag(), 0.0);
  EXPECT_TRUE(std::isnan(complex_means.at(0).at(1).real()));
  EXPECT_DOUBLE_EQ(complex_means.at(0).at(2).real(), 2.0);
  EXPECT_DOUBLE_EQ(complex_means.at(0).at(2).imag(), 1.0);
}

TEST(LibreVna, ATraceModeHoldsMaxAndMinAcrossCyclesAndClearsOnWrite) {
  // The hold lives on the linear levels across cycles (GUI trace.cpp:104); clear_write overwrites.
  std::vector<float> held;
  std::vector<double> const first{0.5, 0.25};
  apply_trace_hold("clear_write", first, held);
  ASSERT_EQ(held.size(), 2U);
  EXPECT_FLOAT_EQ(held.at(0), 0.5F);

  std::vector<double> const louder{0.8, 0.1};
  apply_trace_hold("max_hold", louder, held);
  EXPECT_FLOAT_EQ(held.at(0), 0.8F); // the larger level stays
  EXPECT_FLOAT_EQ(held.at(1), 0.25F);

  std::vector<double> const quieter{0.1, 0.9};
  apply_trace_hold("max_hold", quieter, held);
  EXPECT_FLOAT_EQ(held.at(0), 0.8F);
  EXPECT_FLOAT_EQ(held.at(1), 0.9F);

  // A min hold starts from its own first cycle.
  std::vector<float> minimum;
  apply_trace_hold("min_hold", louder, minimum);
  EXPECT_FLOAT_EQ(minimum.at(0), 0.8F);
  apply_trace_hold("min_hold", quieter, minimum);
  EXPECT_FLOAT_EQ(minimum.at(0), 0.1F);
  EXPECT_FLOAT_EQ(minimum.at(1), 0.1F);

  // The shapes_data write clears the hold, and clear_write overwrites from there.
  minimum.clear();
  apply_trace_hold("clear_write", louder, minimum);
  EXPECT_FLOAT_EQ(minimum.at(0), 0.8F);
  apply_trace_hold("clear_write", quieter, minimum);
  EXPECT_FLOAT_EQ(minimum.at(0), 0.1F);

  // A point no pass carried keeps what the hold has, as the GUI's comparison leaves it.
  std::vector<float> kept{0.5F, 0.25F};
  std::vector<double> const gap{std::numeric_limits<double>::quiet_NaN(), 0.9};
  apply_trace_hold("max_hold", gap, kept);
  EXPECT_FLOAT_EQ(kept.at(0), 0.5F);
  EXPECT_FLOAT_EQ(kept.at(1), 0.9F);
}

TEST(LibreVna, ASParameterTraceModeHoldsByMagnitude) {
  std::vector<std::complex<float>> held;
  apply_trace_hold("max_hold", std::vector<std::complex<double>>{{0.0, 0.5}, {0.5, 0.0}}, held);
  apply_trace_hold("max_hold", std::vector<std::complex<double>>{{-0.8, 0.0}, {0.0, 0.1}}, held);
  EXPECT_EQ(held, (std::vector<std::complex<float>>{{-0.8F, 0.0F}, {0.5F, 0.0F}}));
  apply_trace_hold("min_hold", std::vector<std::complex<double>>{{0.0, -0.2}, {0.9, 0.0}}, held);
  EXPECT_EQ(held, (std::vector<std::complex<float>>{{0.0F, -0.2F}, {0.5F, 0.0F}}));
  apply_trace_hold("clear_write", std::vector<std::complex<double>>{{0.1, 0.0}, {0.1, 0.0}}, held);
  EXPECT_EQ(held, (std::vector<std::complex<float>>{{0.1F, 0.0F}, {0.1F, 0.0F}}));
}

TEST(LibreVna, AZeroSpanAxisCarriesTheDeviceTimes) {
  // The zero-span axis is the device's own times in seconds as explicit points.
  auto const times = time_axis(std::vector<double>{0.0, 1000.0, 2500.0});
  EXPECT_EQ(times.unit, "s");
  auto const *points = std::get_if<std::vector<double>>(&times.points);
  ASSERT_TRUE(points != nullptr);
  ASSERT_EQ(points->size(), 3U);
  EXPECT_DOUBLE_EQ(points->at(0), 0.0);
  EXPECT_DOUBLE_EQ(points->at(1), 0.001);
  EXPECT_DOUBLE_EQ(points->at(2), 0.0025);

  // The frequency axis: a uniform list becomes the Grid from the first to the last, within 1 Hz.
  auto const grid = frequency_axis(std::vector<double>{400000000.0, 450000000.0, 500000000.0});
  EXPECT_EQ(grid.unit, "Hz");
  auto const *uniform = std::get_if<Grid>(&grid.points);
  ASSERT_TRUE(uniform != nullptr);
  EXPECT_DOUBLE_EQ(uniform->start, 400000000.0);
  EXPECT_DOUBLE_EQ(uniform->stop, 500000000.0);
  EXPECT_EQ(uniform->count, 3U);

  // A list that is no grid stays explicit.
  auto const ragged = frequency_axis(std::vector<double>{400000000.0, 460000000.0, 500000001.5});
  EXPECT_TRUE(std::holds_alternative<std::vector<double>>(ragged.points));

  // A log sweep's frequencies do not lie on a grid: the axis carries the device's list.
  auto const log_spaced = frequency_axis(std::vector<double>{1000000.0, 3162277.0, 10000000.0, 31622776.0, 100000000.0});
  EXPECT_TRUE(std::holds_alternative<std::vector<double>>(log_spaced.points));
}

// The power sweep's axis: the per-point excitation in dBm, a Grid while the points lie on one within 0.02 dB (FW
// VNA.cpp:226).
TEST(LibreVna, APowerAxisCarriesTheExcitationInDbm) {
  auto const uniform = power_axis(std::vector<double>{-30.0, -25.0, -20.0});
  EXPECT_EQ(uniform.unit, "dBm");
  auto const *grid = std::get_if<Grid>(&uniform.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, -30.0);
  EXPECT_DOUBLE_EQ(grid->stop, -20.0);
  EXPECT_EQ(grid->count, 3U);

  // The firmware's 1/100 dBm walk stays on the grid within the 0.02 dB tolerance (FW VNA.cpp:226); a point off it
  // keeps the axis explicit.
  auto const stepped = power_axis(std::vector<double>{-30.0, -29.9, -29.8});
  EXPECT_TRUE(std::holds_alternative<Grid>(stepped.points));
  auto const ragged = power_axis(std::vector<double>{-30.0, -29.85, -29.6});
  EXPECT_TRUE(std::holds_alternative<std::vector<double>>(ragged.points));
}

} // namespace
