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
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::sim {

using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;

constexpr double two_pi = 6.283185307179586; // M_PI is not standard
// Every wait checks stop_requested() at least this often, in real time.
constexpr auto running_interval = std::chrono::milliseconds(100); // between two frames of one sweep
constexpr auto wait_slice = std::chrono::milliseconds(10);
// A sweep longer than this on the clock is deaf and reports busy.
constexpr double busy_report_s = 2.0;
constexpr double min_sweep_s = 0.010;
// Real time.
constexpr auto iq_slice = std::chrono::milliseconds(2);
constexpr std::uint32_t iq_block_samples = 4096;
// Every frequency is clamped to it.
constexpr double max_frequency_hz = 6e9;
// The settings it starts with, and those a preset brings back.
constexpr double start_frequency_hz = 88e6;
constexpr double stop_frequency_hz = 108e6;
constexpr std::int64_t start_points = 1001;
constexpr double start_tone_hz = 100e6;
constexpr double start_generator_dbm = -30;
constexpr std::int64_t min_sweep_points = 11;
constexpr std::int64_t max_sweep_points = 10001;
constexpr double min_sweep_time_s = 0.01;
constexpr double max_sweep_time_s = 600.0;
constexpr double min_display_range_db = 10.0;
constexpr double max_display_range_db = 200.0;
constexpr double min_ref_level_dbm = -150.0;
constexpr double max_ref_level_dbm = 50.0;
constexpr double enbw_ratio = 1.065;
// So that the server and e2e tests reach the input warning.
constexpr double max_input_level_dbm = 20.0;
// A frame carries overload while the tone stands more than this above the reference level.
constexpr double overload_margin_db = 10.0;

// A harmonic or spur at this level or below is not there.
constexpr double no_signal_db = -200;
constexpr int highest_harmonic = 5;

// What the analyzer hears beside the tone; the tone and its harmonics come in pulses.
struct Extras {
  double harmonics_dbc = no_signal_db; // every harmonic from the second
  double spur_hz = 150e6;
  double spur_dbm = no_signal_db;
  double duty_percent = 100;
  double period_s = 0.01;
};

// The defaults are within reach of the lowest sample rate.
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

/** Complex baseband of magnitude 1, except AM, whose peak is full scale; PSK sends a fixed pseudo-random sequence. */
[[nodiscard]] std::complex<double> modulated_tone(ToneModulation const &modulation, double offset_hz, double time_s);

// What the generator sends now.
struct CableSignal {
  bool on = false;
  double hz = 0;
  double dbm = 0;
};

[[nodiscard]] CableSignal cable_signal();
void set_cable_signal(CableSignal const &signal);

// 20 dB of cable, a response that rises 10 dB per decade, gain steps that are not the nominal ones and a second antenna 6 dB down.
[[nodiscard]] double cabled_dbfs(CableSignal const &signal, double lna_db, double pga_db, bool second_antenna);

// A change of it changes the schema.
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

// 1-3-10 steps from 10 Hz to 3 MHz.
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

// 0 to -100 dBm, row 0 the top.
constexpr std::uint32_t dpx_columns = 101;
constexpr std::uint32_t dpx_rows = 51;
constexpr std::size_t dpx_lines = 20;
constexpr double dpx_top_dbm = 0.0;
constexpr double dpx_bottom_dbm = -100.0;
constexpr double dpx_decay = 0.9; // what a hit keeps from one frame to the next
constexpr auto dpx_period = std::chrono::milliseconds(100);

inline std::vector<double> const iq_sample_rates = {1e6, 2e6, 4e6};

// 0 dBm is 223.6 mV at 50 Ω: dBµV = dBm + 106.99, dBmV = dBm + 46.99, V and W linear.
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

// -174 + 10 log10(RBW * ENBW) + 10 dB noise figure
inline double noise_floor_dbm(double rbw_hz) RFBENCH_PRE(rbw_hz > 0) { return -174.0 + 10.0 * std::log10(rbw_hz * enbw_ratio) + 10.0; }

inline SteadyTime::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double>(seconds));
}

// In request order; rejected entries move nothing. coerced: an edge collapsed onto the written one; rejected: a negative span.
struct WindowPlan {
  double start = 0;
  double stop = 0;
  bool coerced = false;
  bool rejected = false;
};

// values.cpp
double nearest_on_log_scale(double wanted, std::vector<double> const &allowed);
[[nodiscard]] WindowPlan plan_window(device::Values const &changes, double current_start, double current_stop)
    RFBENCH_PRE(current_start <= current_stop) RFBENCH_POST(plan : plan.start <= plan.stop);

/** A band-pass filter at 2.45 GHz: S11, S21, S12, S22, referred to 50 Ω. */
[[nodiscard]] std::array<std::complex<double>, 4> band_pass_s_parameters(double frequency_hz);

constexpr std::size_t ecal_port_count = 4;

// `none`, `open`, `short`, `load` or `through<p>` per port: one state for the whole process.
[[nodiscard]] std::array<std::string, ecal_port_count> ecal_switches();
void set_ecal_switches(std::array<std::string, ecal_port_count> const &switches);

/**
 * The switched standards, or the filter when every cabled port is `none`. `cabled` is the sim:ecal port of each VNA port from 1,
 * 0: not cabled, which reflects.
 */
[[nodiscard]] std::array<std::complex<double>, 4> ecal_presents(std::array<std::size_t, 2> const &cabled,
                                                                std::array<std::string, ecal_port_count> const &switches, double frequency_hz);

/** The raw S-parameters a VNA with the simulated error box reads. */
[[nodiscard]] std::array<std::complex<double>, 4> through_error_box(std::array<std::complex<double>, 4> const &actual, double frequency_hz);

// Every method runs on the runner's one thread.
class SimDevice final : public device::Device {
public:
  /** A sweep lasts max(sweep_time / speed, 10 ms) on `clock`. */
  SimDevice(device::Clock const &clock, SimOptions const &options);
  ~SimDevice() override; // a generator that goes away stops sending

  device::Schema schema() override;
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Its frame reports them as provenance.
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
    Extras extras;
    double vbw_hz = 0;
    bool vbw_auto = true;
    double ref_dbm = 0; // dBm at the sweep's start, for the overload rule
    double sweep_time_s = 0;
    bool sweep_time_auto = true;
    std::uint64_t sequence = 1;
    std::optional<device::Frame> frame; // made when the first part of the sweep shows
  };

  [[nodiscard]] device::Schema schema_for(Mode mode) const;
  [[nodiscard]] bool known_in_any_mode(device::Id const &id) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  void recompute_derived(); // auto RBW and auto sweep time from span and RBW

  void arm_sweep();

  /** One channel per enabled trace, with the trace-mode hold applied. */
  void show_running_sweep(device::Sink &sink);
  device::StopReason run_sweep(device::Sink &sink);
  [[nodiscard]] device::Frame make_frame(Sweep const &sweep) RFBENCH_PRE(sweep.points > 1 && sweep.rbw_hz > 0 && sweep.start_hz <= sweep.stop_hz);

  /** False when disconnect_after was reached and acquire returns disconnected. */
  bool deliver_sweep(device::Sink &sink);

  /** dBm, with the max hold or the ten-sweep power average applied. */
  [[nodiscard]] std::vector<double> processed_trace(Sweep const &sweep, std::size_t channel_index, std::size_t channel_count,
                                                    std::vector<double> raw);

  /** At the real sample rate. */
  [[nodiscard]] device::Result<void> acquire_iq(device::Sink &sink);

  [[nodiscard]] device::Result<void> acquire_dpx(device::Sink &sink);

  /** For read, run and non-shaping writes: the frame is kept for the next acquire. An error when a close or cancel ended the wait. */
  [[nodiscard]] std::optional<device::Error> wait_for_pending_sweep(device::Progress &progress);
  void set_busy(device::Progress &progress, SteadyTime until);
  void clear_busy(device::Progress &progress);

  /** The slice is real time, so a close or cancel is seen within ~10 ms. Returns the stop that ended the wait early. */
  device::StopReason wait_until(SteadyTime deadline, device::Progress &progress);

  /** Real time, not scaled by speed; false when a stop came first. */
  static bool sleep_real(std::chrono::nanoseconds span, device::Progress &progress) RFBENCH_PRE(span.count() >= 0);

  [[nodiscard]] device::WriteResult apply_change(device::Id const &id, device::Value const &value, WindowPlan const &window);

  // Null for another id.
  [[nodiscard]] double *extra_setting(device::Id const &id);
  [[nodiscard]] device::WriteResult write_mode(device::Id const &id, device::Value const &value);
  [[nodiscard]] device::WriteResult write_real(device::Id const &id, device::Value const &value, WindowPlan const &window);
  // Clamped to 0-6 GHz.
  [[nodiscard]] device::WriteResult write_cable_gain(device::Id const &id, double wanted);
  [[nodiscard]] std::optional<device::Value> cable_value(device::Id const &id) const; // of the cabled receiver's controls
  // Fills the provenance and the overload flag; returns the tone's frequency and amplitude, 0 when off.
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
  double start_hz = start_frequency_hz;
  double stop_hz = stop_frequency_hz;
  std::int64_t points = start_points;
  double rbw_hz = 0; // resolved by recompute_derived() from span/500 when rbw_auto
  bool rbw_auto = true;
  double vbw_hz = 0; // the RBW while vbw_auto
  bool vbw_auto = true;
  Extras extras;
  std::string detector = "peak";
  std::string trace_mode = "clear_write";
  double sweep_time_s = 0; // resolved by recompute_derived() from span and RBW when sweep_time_auto
  bool sweep_time_auto = true;
  double ref_level = -20;        // in unit; plugin-side, shapes no data
  std::string unit = "dBm";      // a write of it is a schema change
  double display_range_db = 100; // plugin-side
  bool trace2 = false;
  bool continuous = true;
  double tone_hz = start_tone_hz;
  double tone_dbm = -40;
  double generator_hz = start_tone_hz;
  double generator_dbm = start_generator_dbm;
  bool generator_output = false;
  double iq_center_hz = start_tone_hz;
  double iq_sample_rate_hz = 1e6;
  // And whether this device has been the cable's generator.
  std::string antenna = "a";
  double lna_db = 10;
  double pga_db = 10;
  bool drives_cable = false;
  std::int64_t iq_overflow_every = 0;
  ToneModulation modulation;
  std::uint64_t writes = 0;            // counted for reject_write
  std::uint64_t settings_sequence = 1; // increments on every shapes_data change
  std::uint64_t sweeps_done = 0;       // device_sweep_count
  Sweep pending;                       // in progress, or finished and not yet delivered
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
