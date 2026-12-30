#ifndef RFBENCH_PLUGIN_LIBREVNA_COMPUTE_HPP
#define RFBENCH_PLUGIN_LIBREVNA_COMPUTE_HPP

#include <complex>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "librevna_protocol.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// The same results as the LibreVNA GUI's.

namespace rfbench::plugins::librevna {

// The values are the places in the choices of s_parameters.select and trace[1].mode.
enum class SParameterSet : std::uint8_t { forward, full, reverse };
enum class TraceMode : std::uint8_t { clear_write, max_hold, min_hold, average };

// Forward measures with port 1 in stage 0; full adds port 2 in stage 1 (GUI librevnadriver.cpp:490).
struct ExcitedPort {
  std::uint8_t port;  // 1 or 2
  std::uint8_t stage; // the stage field of the description byte
};

[[nodiscard]] std::span<ExcitedPort const> excited_ports(SParameterSet set) RFBENCH_POST(ports : !ports.empty());
[[nodiscard]] std::vector<std::string> sparameter_channels(SParameterSet set);

/**
 * S_ij = receiver(i, stage of j) / reference(j, stage of j), uncorrected (GUI librevnadriver.cpp:764); in the order of
 * `sparameter_channels`.
 */
[[nodiscard]] std::vector<std::complex<double>> sparameters_of(VnaDatapoint const &point, std::span<ExcitedPort const> const ports)
    RFBENCH_POST(out : out.size() == 2 * ports.size());

/** 1.0 is 0 dBm (GUI util.h:30); a level of zero or less becomes −∞ or NaN. */
[[nodiscard]] float to_dbm(float linear);

/** A point no pass carried is NaN. */
[[nodiscard]] std::vector<double> mean_per_point(std::span<double const> sums, std::span<std::uint32_t const> const counts)
    RFBENCH_POST(means : means.size() == counts.size());

/** By [channel][point]; a point no pass carried is NaN. */
[[nodiscard]] std::vector<std::vector<std::complex<double>>> mean_complex(std::span<std::vector<std::complex<double>> const> sums,
                                                                          std::span<std::uint32_t const> counts);

/** Across cycles, as in GUI trace.cpp:104; `held` is empty before the first cycle. Not for the average mode. */
void apply_trace_hold(TraceMode mode, std::span<double const> const current, std::vector<float> &held) RFBENCH_PRE(mode != TraceMode::average)
    RFBENCH_POST(held.size() == current.size());

/** Running mean of the power, the newest sweep with the weight 1/`sweeps`. */
void average_levels(std::span<double const> const current, std::int64_t sweeps, std::vector<float> &held) RFBENCH_PRE(sweeps > 0)
    RFBENCH_POST(held.size() == current.size());

/** By magnitude; the held value keeps the phase it arrived with. */
void apply_trace_hold(TraceMode mode, std::span<std::complex<double> const> const current, std::vector<std::complex<float>> &held)
    RFBENCH_PRE(mode != TraceMode::average) RFBENCH_POST(held.size() == current.size());

/** Hz; a uniform grid when the points lie on one within 1 Hz, else the list. */
[[nodiscard]] device::Axis frequency_axis(std::span<double const> frequencies);

/** dBm; a uniform grid when the points lie on one within 0.02 dB, else the list. */
[[nodiscard]] device::Axis power_axis(std::span<double const> powers_dbm);

/** The device's own times, in s. */
[[nodiscard]] device::Axis time_axis(std::span<double const> times_us);

} // namespace rfbench::plugins::librevna

#endif
