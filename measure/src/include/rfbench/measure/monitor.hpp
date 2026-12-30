#ifndef RFBENCH_MEASURE_MONITOR_HPP
#define RFBENCH_MEASURE_MONITOR_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/limits.hpp"
#include "rfbench/transport/contract.hpp"

// Long-term monitoring: the sweeps over their limits, as events.

namespace rfbench::measure {

using MonitorTime = std::chrono::system_clock::time_point;

// One sweep against its limits.
struct MonitorSweep {
  MonitorTime time{};
  std::vector<double> x;
  std::vector<double> level;  // in `unit`
  std::vector<double> limit;  // in `unit`
  std::vector<double> margin; // dB, negative over the limit; NaN: not judged
  std::string unit;
  double rbw = 0;      // 0: unknown
  std::string problem; // why nothing is judged, or which line is not
};

/**
 * The margins of one corrected sweep, the worst over the lines or against the threshold.
 *
 * @param frame a whole sweep, its corrections applied
 * @param schema the device's schema, for the tags of the provenance
 * @param lines absolute lines or lines relative to the reference level; empty: the threshold counts
 * @param threshold an upper limit in the channel's unit, for no lines
 *
 * @return the sweep, with `problem` set when no point can be judged or a line is out
 */
[[nodiscard]] MonitorSweep judge_sweep(device::Frame const &frame, device::Schema const &schema, std::vector<LimitSpec> const &lines,
                                       std::optional<double> threshold);

// A signal over the limit, or a note: the settings changed or sweeps are missing.
struct MonitorEvent {
  std::uint64_t id = 0;
  MonitorTime start{};
  std::optional<MonitorTime> end; // nullopt: still there
  std::string note;               // "" for a signal
  double x = 0;                   // x, level, limit and margin are of the worst sweep
  double level = 0;
  double limit = 0;
  double margin = 0;       // dB
  std::uint64_t count = 0; // sweeps over the limit
};

// The worst margin per time bin; the bin width doubles when the bins are full.
struct MonitorTimeline {
  static constexpr std::size_t capacity = 720;
  MonitorTime start{};
  double bin_s = 1;
  std::vector<std::optional<double>> margins;

  void add(MonitorTime time, std::optional<double> margin);
};

// Points over the limit less the hysteresis that lie close together.
struct MonitorGroup {
  double low = 0;
  double high = 0;
  std::size_t worst = 0; // the point
};

/** The events of a stream of sweeps, in bounded memory. */
class Monitor {
public:
  static constexpr std::size_t event_capacity = 10000;
  static constexpr std::size_t open_capacity = 100;

  /**
   * @param hysteresis_db how far below the limit a signal has to be to count as gone
   * @param hold_s how long it has to stay there
   */
  Monitor(double hysteresis_db, double hold_s) : hysteresis(hysteresis_db), hold(hold_s) {}

  /** Judges one sweep; returns the entries it finished. */
  std::vector<MonitorEvent> add(MonitorSweep const &sweep);

  /** Ends the open events; a note adds an entry of its own. Returns the entries finished. */
  std::vector<MonitorEvent> end(MonitorTime time, std::string const &note = {});

  /** Every entry held, open ones too, in the order of their ids. */
  [[nodiscard]] std::vector<MonitorEvent> events() const;

  [[nodiscard]] std::size_t size() const { return finished.size() + open.size(); }
  // entries the capacity took away
  [[nodiscard]] std::uint64_t dropped() const { return dropped_count; }
  // the id of the newest entry; 0: none yet
  [[nodiscard]] std::uint64_t last_id() const { return next_id; }
  [[nodiscard]] MonitorTimeline const &timeline() const { return bins; }

private:
  struct Open {
    MonitorEvent event;
    double low = 0; // where it was last
    double high = 0;
    MonitorTime seen{};
  };

  /** Ends the open events where the sweeps break off: a gap, or a moved axis. */
  std::vector<MonitorEvent> break_off(MonitorSweep const &sweep);
  static void follow(Open &one, MonitorSweep const &sweep, std::vector<MonitorGroup> const &groups, std::vector<bool> &claimed, double near);
  void keep(MonitorEvent event, std::vector<MonitorEvent> &out);
  void trim();

  double hysteresis;
  double hold;
  std::deque<MonitorEvent> finished;
  std::vector<Open> open;
  MonitorTimeline bins;
  std::uint64_t next_id = 0;
  std::uint64_t dropped_count = 0;
  // Of the last sweep: its axis, to tell a change of settings and a gap.
  struct LastSweep {
    MonitorTime time{};
    double interval = 0; // s, from the sweep before; a gap is no interval
    double first_x = 0;
    double last_x = 0;
    std::size_t points = 0;
    std::string unit;
    double rbw = 0;
  };
  std::optional<LastSweep> last;
};

} // namespace rfbench::measure

#endif
