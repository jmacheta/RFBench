#ifndef RFBENCH_PLUGIN_SOAPY_POINTS_HPP
#define RFBENCH_PLUGIN_SOAPY_POINTS_HPP

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

enum class Detector : std::uint8_t { peak, neg_peak, sample, rms };
enum class TraceMode : std::uint8_t { clear_write, max_hold, min_hold, average };

[[nodiscard]] Detector detector_of(std::string_view id);
[[nodiscard]] TraceMode trace_mode_of(std::string_view id);

/** Evenly spaced points, the first at `start` and the last at `stop`. */
struct PointGrid {
  double start = 0;
  double stop = 0;
  std::size_t count = 1;
};

/** Power bins, each `spacing` wide around its center. */
struct Bins {
  std::span<float const> power;
  double first = 0; // the center of the first
  double spacing = 1;
};

/**
 * Combines bins into points. A point stands for the cell half way to its neighbours, cut at the ends of the grid. `rms` takes the part of each bin
 * that lies in the cell, so that the sum over the points is the power of the bins.
 */
class PointAccumulator {
public:
  PointAccumulator(PointGrid grid, Detector detector) RFBENCH_PRE(grid.count > 0 && grid.start < grid.stop);

  /** Takes what lies in [from, until]; the parts of one sweep meet without a bin twice or missing. */
  void add(Bins const &bins, double from, double until) RFBENCH_PRE(bins.spacing > 0 && from < until);

  /** Linear power; NaN for a point that nothing was added to. */
  [[nodiscard]] std::vector<float> points() const;

  /** How many points are whole when everything up to `until` was added. */
  [[nodiscard]] std::size_t whole_until(double until) const RFBENCH_POST(out : out <= grid.count);

  [[nodiscard]] PointGrid const &axis() const { return grid; }

private:
  [[nodiscard]] std::size_t cell_of(double position) const;
  void add_shares(double power, double low, double high);
  void detect(double power, double position);

  PointGrid grid;
  Detector detector;
  double step;
  std::vector<double> sum; // power times width
  std::vector<double> width;
  std::vector<double> detected;      // NaN: no bin has its center in the cell
  std::vector<double> sample_offset; // of the bin taken by `sample` from the point
};

/** The running average, maximum or minimum of a trace, in linear power. */
class TraceHold {
public:
  void restart() { held.clear(); }

  /** Takes a whole sweep and gives the trace to show. After `count` sweeps the average forgets exponentially. */
  [[nodiscard]] std::vector<float> add(std::span<float const> power, TraceMode mode, std::size_t count) RFBENCH_PRE(count > 0);

  /** What `add` would give; for a sweep under way. */
  [[nodiscard]] std::vector<float> preview(std::span<float const> power, TraceMode mode, std::size_t count) const;

private:
  std::vector<float> held;
  std::size_t sweeps = 0;
};

/** In place, linear power to dB, floored at -300 dB. NaN stays. */
void to_db(std::span<float> power);

} // namespace rfbench::plugins::soapy

#endif
