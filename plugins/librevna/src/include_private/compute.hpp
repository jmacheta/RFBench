#ifndef RFBENCH_PLUGIN_LIBREVNA_COMPUTE_HPP
#define RFBENCH_PLUGIN_LIBREVNA_COMPUTE_HPP

#include <complex>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_protocol.hpp"

// What the plugin computes from the raw packets, exactly as the GUI computes it: the S-parameters from the receiver
// values, the dBm levels, the axes and the trace hold.

namespace rfbench::plugins::librevna {

// The excited ports of the S-parameter set and the stage each one measures at (GUI librevnadriver.cpp:490): forward
// measures S11 and S21 with port 1 in stage 0; full adds S12 and S22 with port 2 in stage 1.
struct ExcitedPort {
  std::uint8_t port;  // 1 or 2
  std::uint8_t stage; // the stage field of the description byte
};

[[nodiscard]] std::vector<ExcitedPort> excited_ports(std::string_view sparameters);
[[nodiscard]] std::vector<std::string> sparameter_channels(std::string_view sparameters);

/**
 * Assembles the S-parameters of one datapoint the way the GUI does it (GUI librevnadriver.cpp:764): for every excited
 * port j, S_ij = receiver(i, stage of j) / reference(j, stage of j), both found by `receiver_value`; no calibration is
 * applied, so the ratio is what the frame carries.
 *
 * @param point the datapoint
 * @param ports the excited ports and their stages
 *
 * @return one value per channel of `sparameter_channels`, in that order; a pair whose receiver value is missing is NaN,
 * as the GUI's lookup returns it (FW Protocol.hpp:96)
 */
[[nodiscard]] std::vector<std::complex<double>> sparameters_of(VnaDatapoint const &point, std::span<ExcitedPort const> ports);

/**
 * The dBm of a linear level, 20·log10 of it as the GUI displays it (GUI util.h:30); a level of zero or less becomes
 * −∞ or NaN, as the GUI's does, and is not clamped.
 *
 * @param linear the device's float, where 1.0 = 0 dBm
 *
 * @return the level in dBm
 */
[[nodiscard]] float to_dbm(float linear);

/**
 * The mean of the passes that arrived per point: a point no pass carried is NaN.
 *
 * @param sums the accumulated values per point
 * @param counts the passes each point arrived in
 *
 * @return the mean per point, one entry per point of `counts`
 */
[[nodiscard]] std::vector<double> mean_per_point(std::span<double const> sums, std::span<std::uint32_t const> counts);

/**
 * The mean of the complex passes per point of every channel.
 *
 * @param sums the accumulated values, [channel][point]
 * @param counts the passes each point arrived in, [point]
 *
 * @return the mean per channel and point; a point no pass carried is NaN
 */
[[nodiscard]] std::vector<std::vector<std::complex<double>>> mean_complex(std::span<std::vector<std::complex<double>> const> sums,
                                                                          std::span<std::uint32_t const> counts);

/**
 * The trace hold of the analyzer, as the GUI's trace does it (GUI trace.cpp:104): max_hold keeps the larger linear
 * level per point, min_hold the smaller, across cycles; clear_write overwrites.
 *
 * @param mode the option id of trace[1].mode
 * @param current the cycle's mean linear levels
 * @param held the held levels, empty before the first cycle; filled and returned
 */
void apply_trace_hold(std::string_view mode, std::span<double const> current, std::vector<float> &held);

/**
 * The same hold on a complex S-parameter, by magnitude; the held value keeps the phase it arrived with.
 *
 * @param mode the option id of trace[1].mode
 * @param current the cycle's mean values
 * @param held the held values of one channel, empty before the first cycle; filled and returned
 */
void apply_trace_hold(std::string_view mode, std::span<std::complex<double> const> current, std::vector<std::complex<float>> &held);

/**
 * The axis of a frame: a uniform grid from the first to the last frequency when the points lie on one within 1 Hz, the
 * explicit list otherwise.
 *
 * @param frequencies the point frequencies in Hz
 *
 * @return the axis, unit Hz
 */
[[nodiscard]] device::Axis frequency_axis(std::span<double const> frequencies);

/**
 * The axis of a power sweep's frame: a uniform grid from the first to the last excitation when the points lie on one
 * within 0.02 dB, the explicit list otherwise.
 *
 * @param powers_dbm the point excitations in dBm
 *
 * @return the axis, unit dBm
 */
[[nodiscard]] device::Axis power_axis(std::span<double const> powers_dbm);

/**
 * The zero-span axis: the device's own times in seconds as explicit points.
 *
 * @param times_us the device's µs per point
 *
 * @return the axis, unit s
 */
[[nodiscard]] device::Axis time_axis(std::span<double const> times_us);

} // namespace rfbench::plugins::librevna

#endif
