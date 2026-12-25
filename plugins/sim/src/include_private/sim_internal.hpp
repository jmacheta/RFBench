#ifndef RFBENCH_PLUGIN_SIM_INTERNAL_HPP
#define RFBENCH_PLUGIN_SIM_INTERNAL_HPP

#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"

// The sim plugin's internal interface: the SimDevice class, its constants and the helpers that more than one source
// file shares; everything else stays file-local.

namespace rfbench::plugins::sim {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;

constexpr double two_pi = 6.283185307179586; // 2 * pi, M_PI is not standard
// One timed-wait slice: every wait checks stop_requested() at least this often, in real time.
constexpr auto wait_slice = std::chrono::milliseconds(10);
// A sweep longer than this on the clock is deaf and reports busy.
constexpr double busy_report_s = 2.0;
// A sweep is never shorter than this on the clock.
constexpr double min_sweep_s = 0.010;
// The shortest real-time slice an IQ block waits in.
constexpr auto iq_slice = std::chrono::milliseconds(2);
// The IQ block size in samples.
constexpr std::uint32_t iq_block_samples = 4096;
// The top of the tuning range every frequency is clamped to.
constexpr double max_frequency_hz = 6e9;
// The sweep-points range of sweep.points.
constexpr std::int64_t min_sweep_points = 11;
constexpr std::int64_t max_sweep_points = 10001;
// The sweep-time range of sweep_time.
constexpr double min_sweep_time_s = 0.01;
constexpr double max_sweep_time_s = 600.0;
// The display-range range of display.range.
constexpr double min_display_range_db = 10.0;
constexpr double max_display_range_db = 200.0;
// The ENBW ratio the noise floor uses and enbw_ratio reports.
constexpr double enbw_ratio = 1.065;
// The maximum safe input level max_input_level reports: a plugin-side constant, so that the server and e2e tests reach
// the input warning.
constexpr double max_input_level_dbm = 20.0;
// A frame carries overload while the tone's level stands more than this above the reference level in dBm.
constexpr double overload_margin_db = 10.0;

// The modulation of the tone in iq mode; the defaults are within reach of the lowest sample rate.
struct ToneModulation {
  std::string kind = "none"; // none, am, fm, pm or psk
  double am_depth = 50;      // %
  double am_rate_hz = 1e3;
  double fm_deviation_hz = 5e3;
  double fm_rate_hz = 1e3;
  double pm_deviation_rad = 1;
  double pm_rate_hz = 1e3;
  double psk_rate_hz = 1e4; // symbols per second
};

/**
 * The modulated tone's complex baseband at a time: AM scaled so that its peak is full scale, FM and PM a sine of the
 * given deviation, PSK four phases with rectangular symbols from a fixed pseudo-random sequence.
 *
 * @param modulation the modulation
 * @param offset_hz the carrier's distance from the center
 * @param time_s the stream time
 *
 * @return the sample, of magnitude 1 except for AM
 */
[[nodiscard]] std::complex<double> modulated_tone(ToneModulation const &modulation, double offset_hz, double time_s);

// The cable from the simulated generator to the simulated receiver: what the generator sends now.
struct CableSignal {
  bool on = false;
  double hz = 0;
  double dbm = 0;
};

[[nodiscard]] CableSignal cable_signal();
void set_cable_signal(CableSignal const &signal);

// What the cabled receiver reads of the signal, dB relative to full scale: 20 dB of cable, a response that rises 10 dB
// per decade, gain steps that are not the nominal ones and a second antenna 6 dB down.
[[nodiscard]] double cabled_dbfs(CableSignal const &signal, double lna_db, double pga_db, bool second_antenna);

// The device mode; a change of it changes the schema.
enum class Mode { analyzer, generator, iq, dpx };

inline std::string mode_name(Mode mode) {
  switch(mode) {
  case Mode::analyzer:
    return "analyzer";
  case Mode::generator:
    return "generator";
  case Mode::iq:
    return "iq";
  case Mode::dpx:
    return "dpx";
  }
  return "";
}

inline Mode mode_from(std::string_view name) {
  if(name == "generator") {
    return Mode::generator;
  }
  if(name == "iq") {
    return Mode::iq;
  }
  if(name == "dpx") {
    return Mode::dpx;
  }
  return Mode::analyzer;
}

// The RBW ladder of the simulator: 1-3-10 steps from 10 Hz to 3 MHz.
inline std::vector<double> const &rbw_ladder() {
  static std::vector<double> const values = [] {
    std::vector<double> ladder;
    for(double decade = 10; decade <= 3e6; decade *= 10) {
      ladder.push_back(decade);
      ladder.push_back(3 * decade);
    }
    return ladder;
  }();
  return values;
}

// The simulated DPX: a small persistence bitmap over 0 to -100 dBm (row 0 the top), a spectrogram of the newest lines and
// one set of frames per period.
constexpr std::uint32_t dpx_columns = 101;
constexpr std::uint32_t dpx_rows = 51;
constexpr std::size_t dpx_lines = 20;
constexpr double dpx_top_dbm = 0.0;
constexpr double dpx_bottom_dbm = -100.0;
constexpr double dpx_decay = 0.9; // what a hit keeps from one frame to the next
constexpr auto dpx_period = std::chrono::milliseconds(100);

// The sample-rate choices of iq mode.
inline std::vector<double> const iq_sample_rates = {1e6, 2e6, 4e6};

// A level in the sim's unit back to dBm and a dBm level into the unit: 0 dBm is 223.6 mV at 50 Ω, so dBµV = dBm +
// 106.99, dBmV = dBm + 46.99, V and W linear.
inline double to_dbm(std::string_view unit, double value) {
  if(unit == "dBµV") {
    return value - 106.99;
  }
  if(unit == "dBmV") {
    return value - 46.99;
  }
  if(unit == "V") {
    return 20.0 * std::log10(value) + 13.01;
  }
  if(unit == "W") {
    return 10.0 * std::log10(value) + 30.0;
  }
  return value; // dBm
}

inline double from_dbm(double dbm, std::string_view unit) {
  if(unit == "dBµV") {
    return dbm + 106.99;
  }
  if(unit == "dBmV") {
    return dbm + 46.99;
  }
  if(unit == "V") {
    return std::pow(10.0, (dbm - 13.01) / 20.0);
  }
  if(unit == "W") {
    return std::pow(10.0, (dbm - 30.0) / 10.0);
  }
  return dbm;
}

// The noise floor in dBm: -174 + 10 log10(RBW * ENBW) + 10 dB noise figure.
inline double noise_floor_dbm(double rbw_hz) { return -174.0 + 10.0 * std::log10(rbw_hz * enbw_ratio) + 10.0; }

// A duration in seconds as the steady clock's duration.
inline SteadyTime::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(seconds));
}

// The window a write would end with: its window entries applied in request order on the current window; entries the
// branches of write reject move nothing. coerced: an edge collapsed onto the written one; rejected: a negative span
// inverts the window and there is no edge to keep.
struct WindowPlan {
  double start = 0;
  double stop = 0;
  bool coerced = false;
  bool rejected = false;
};

// The log-scale coercion and the window plan of a write (values.cpp).
double nearest_on_log_scale(double wanted, std::vector<double> const &allowed);
[[nodiscard]] WindowPlan plan_window(device::Values const &changes, double current_start, double current_stop);

/**
 * The S-parameters of the simulated network analyzer's device under test, a band-pass filter at 2.45 GHz.
 *
 * @param frequency_hz the stimulus frequency
 *
 * @return S11, S21, S12, S22, complex linear, referred to 50 Ω
 */
[[nodiscard]] std::array<std::complex<double>, 4> band_pass_s_parameters(double frequency_hz);

// The number of ports of sim:ecal.
constexpr std::size_t ecal_port_count = 4;

// The switches of sim:ecal, `none`, `open`, `short`, `load` or `through<p>` per port: one state for the whole process.
[[nodiscard]] std::array<std::string, ecal_port_count> ecal_switches();
void set_ecal_switches(std::array<std::string, ecal_port_count> const &switches);

/**
 * What a two-port VNA cabled to sim:ecal sees at the end of its cables: the switched standards, or the filter when every
 * cabled port is `none`; a port that is not cabled reflects.
 *
 * @param cabled the sim:ecal port of each VNA port from 1, 0: not cabled
 * @param switches the module's switches
 * @param frequency_hz the frequency
 *
 * @return S11, S21, S12, S22
 */
[[nodiscard]] std::array<std::complex<double>, 4> ecal_presents(std::array<std::size_t, 2> const &cabled,
                                                                std::array<std::string, ecal_port_count> const &switches, double frequency_hz);

/**
 * The raw S-parameters a VNA with the simulated error box reads.
 *
 * @param actual S11, S21, S12, S22 at the end of the cables
 * @param frequency_hz the frequency
 *
 * @return S11, S21, S12, S22
 */
[[nodiscard]] std::array<std::complex<double>, 4> through_error_box(std::array<std::complex<double>, 4> const &actual, double frequency_hz);

// One simulated device. Every method runs on the runner's one thread; no locks inside.
class SimDevice final : public device::Device {
public:
  /**
   * Creates the device in its default state: analyzer mode, 88-108 MHz, 1001 points, everything auto.
   *
   * @param clock the time source for waits; a sweep lasts max(sweep_time / speed, 10 ms) on it
   * @param options the address options
   */
  SimDevice(device::Clock const &clock, SimOptions const &options);
  ~SimDevice() override; // a generator that goes away stops sending

  device::Schema schema() override;
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // The values a running sweep was taken under; its frame reports them as provenance.
  struct Sweep {
    bool running = false;
    SteadyTime end{};
    double clock_duration_s = 0; // the sweep's length on the clock; over 2 s reports busy
    std::chrono::system_clock::time_point wall_start{};
    double start_hz = 0;
    double stop_hz = 0;
    std::int64_t points = 0;
    double rbw_hz = 0;
    bool rbw_auto = true;
    std::string detector;
    std::string trace_mode;
    std::string unit; // the level symbol the frame's numbers come in
    bool trace2 = false;
    double tone_hz = 0;
    double tone_dbm = 0;
    double ref_dbm = 0; // the reference level in dBm at the sweep's start; the overload rule compares against it
    double sweep_time_s = 0;
    bool sweep_time_auto = true;
    std::uint64_t sequence = 1;
  };

  /**
   * Builds the schema for one mode; it reads no device state beyond the current settings.
   *
   * @param mode the mode whose parameters, actions and stream the device has now
   *
   * @return the schema describing the device in that mode
   */
  [[nodiscard]] device::Schema schema_for(Mode mode) const;
  /** Whether any mode's schema has the parameter. */
  [[nodiscard]] bool known_in_any_mode(device::Id const &id) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const; // the value as the settings have it now
  void recompute_derived();                                         // auto RBW and auto sweep time from span and RBW

  /** Snapshots the current settings into a sweep and starts it; the frame it delivers reports them as provenance. */
  void arm_sweep();

  /**
   * Builds the spectrum frame for a finished sweep from its settings snapshot.
   *
   * @param sweep the sweep whose values and sequence the frame carries
   *
   * @return the frame, with one channel per enabled trace and the trace-mode hold applied
   */
  [[nodiscard]] device::Frame make_frame(Sweep const &sweep);

  /**
   * Delivers the finished sweep's frame and announces the busy state of the next one.
   *
   * @param sink where the frame and the busy states go
   *
   * @return false when disconnect_after was reached and acquire returns disconnected
   */
  bool deliver_sweep(device::Sink &sink);

  /**
   * One channel's raw trace as the frame carries it: the device's trace mode applied.
   *
   * @param sweep the settings the trace was taken under
   * @param channel_index the channel's slot in the hold buffers
   * @param channel_count the frame's channels, the size the hold buffers grow to
   * @param raw the trace in dBm, one value per point
   *
   * @return the trace in dBm with the max hold or the ten-sweep power average applied
   */
  [[nodiscard]] std::vector<double> processed_trace(Sweep const &sweep, std::size_t channel_index, std::size_t channel_count,
                                                    std::vector<double> raw);

  /** Delivers IQ blocks at the real sample rate until a stop is requested; the analyzer loop's counterpart. */
  [[nodiscard]] device::Result<void> acquire_iq(device::Sink &sink);

  /** Delivers the DPX mode's three frames every period until a stop is requested. */
  [[nodiscard]] device::Result<void> acquire_dpx(device::Sink &sink);

  /**
   * The deaf wait of read, run and non-shaping writes: waits out a pending sweep and keeps its frame for the next acquire.
   *
   * @param progress the caller's Progress, on which busy_until is reported for a long pending sweep
   *
   * @return an error when a close or cancel ended the wait, nullopt otherwise
   */
  [[nodiscard]] std::optional<device::Error> wait_for_pending_sweep(device::Progress &progress);
  void set_busy(device::Progress &progress, SteadyTime until);
  void clear_busy(device::Progress &progress);

  /**
   * Waits until the clock reaches the deadline; the slice is real time so a close or cancel is seen within ~10 ms.
   *
   * @return the stop that ended the wait early, or StopReason::none when the deadline was reached
   */
  device::StopReason wait_until(SteadyTime deadline, device::Progress &progress);

  /**
   * Waits out a span of real time; used for IQ blocks, which are not scaled by speed.
   *
   * @return false when a stop was requested before the span elapsed
   */
  static bool sleep_real(std::chrono::nanoseconds span, device::Progress &progress);

  /**
   * Applies one change entry: the check against the current mode's schema, then the mode switch, a real with its
   * coercion and clamping, a window entry, an integer, a boolean, a choice.
   *
   * @param id the parameter the entry names
   * @param value the value the entry requests
   * @param window the window plan the write computed
   *
   * @return what the device did with the entry
   */
  [[nodiscard]] device::WriteResult apply_change(device::Id const &id, device::Value const &value, WindowPlan const &window);

  // The write of one entry, dispatched by what the entry is: the mode switch, a real with its coercion and clamping, a
  // window entry, an integer, a boolean, a choice. Each returns what the device did.
  [[nodiscard]] device::WriteResult write_mode(device::Id const &id, device::Value const &value);
  [[nodiscard]] device::WriteResult write_real(device::Id const &id, device::Value const &value, WindowPlan const &window);
  // The write of one of the three frequencies: outside 0-6 GHz it clamps to the nearest limit.
  [[nodiscard]] device::WriteResult write_cable_gain(device::Id const &id, double wanted);
  [[nodiscard]] std::optional<device::Value> cable_value(device::Id const &id) const; // of the cabled receiver's controls
  // Puts the cable's signal into a frame's provenance and overload flag; the tone's frequency and amplitude, 0 when off.
  [[nodiscard]] std::pair<double, double> hear_cable(device::Frame &frame);
  [[nodiscard]] device::WriteResult write_frequency(device::Id const &id, device::Value const &value, double wanted);
  [[nodiscard]] device::WriteResult write_window(device::Id const &id, double wanted, WindowPlan const &window);
  [[nodiscard]] device::WriteResult write_integer(device::Id const &id, std::int64_t wanted);
  [[nodiscard]] device::WriteResult write_boolean(device::Id const &id, bool wanted);
  [[nodiscard]] device::WriteResult write_choice(device::Id const &id, std::string const &wanted);

  device::Clock const &clock;
  SimOptions options;
  std::mt19937_64 rng;

  Mode mode = Mode::analyzer;
  // analyzer settings
  double start_hz = 88e6;
  double stop_hz = 108e6;
  std::int64_t points = 1001;
  double rbw_hz = 0; // resolved by recompute_derived() from span/500 when rbw_auto
  bool rbw_auto = true;
  std::string detector = "peak";
  std::string trace_mode = "clear_write";
  double sweep_time_s = 0; // resolved by recompute_derived() from span and RBW when sweep_time_auto
  bool sweep_time_auto = true;
  double ref_level = -20;        // top of the display's level axis, in unit; plugin-side, shapes no data
  std::string unit = "dBm";      // the level unit; a write of it is a schema change
  double display_range_db = 100; // level span from the reference level down; plugin-side
  bool trace2 = false;
  bool continuous = true;
  // signal and generator settings
  double tone_hz = 100e6;
  double tone_dbm = -40;
  double generator_hz = 100e6;
  double generator_dbm = -30;
  bool generator_output = false;
  // iq settings
  double iq_center_hz = 100e6;
  double iq_sample_rate_hz = 1e6;
  // the cabled receiver's controls, and whether this device has been the cable's generator
  std::string antenna = "a";
  double lna_db = 10;
  double pga_db = 10;
  bool drives_cable = false;
  std::int64_t iq_overflow_every = 0;
  ToneModulation modulation;
  // bookkeeping
  std::uint64_t writes = 0;            // counted for reject_write
  std::uint64_t settings_sequence = 1; // increments on every shapes_data change
  std::uint64_t sweeps_done = 0;       // device_sweep_count
  Sweep pending;                       // the sweep in progress or finished and not yet delivered
  bool armed_once = false;             // single_sweep armed one sweep
  bool busy_set = false;               // the busy state currently reported to the Progress
  std::uint64_t iq_blocks = 0;         // blocks of the current stream run
  double iq_time_s = 0;                // x position of the next IQ block, in s from the stream start
  bool first_read_done = false;
  std::uint64_t dpx_sequence = 0; // the sequence the bitmap and the lines belong to
  std::vector<float> dpx_hits;
  std::deque<std::vector<float>> dpx_history;                 // the newest line first
  std::uint64_t held_sequence = 0;                            // the sequence the trace hold buffers belong to
  std::vector<std::deque<std::vector<double>>> power_history; // per channel: up to 10 sweeps in mW for trace_mode average
  std::vector<std::vector<double>> max_hold_dbm;              // per channel: the held trace of trace_mode max_hold
};

} // namespace rfbench::plugins::sim

#endif
