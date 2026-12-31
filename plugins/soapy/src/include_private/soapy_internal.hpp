#ifndef RFBENCH_PLUGIN_SOAPY_INTERNAL_HPP
#define RFBENCH_PLUGIN_SOAPY_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

#include "fft.hpp"
#include "generator.hpp"
#include "points.hpp"
#include "rfbench/plugins/soapy/soapy_api.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

using std::views::enumerate;
using std::views::iota;

// Fraction of the sample rate, below the anti-alias roll-off.
constexpr double usable_band_fraction = 0.8;
// In bins of the requested RBW: above the widest main-lobe half-width of the windows (flat top, 5 bins).
constexpr int lo_guard_bins = 8;
// The skirt of the LimeSDR's DC spike stays above the noise floor this far from the LO.
constexpr double lo_guard_hz = 150e3;
// Where the converter leaves no wide spike at the LO.
constexpr double narrow_lo_guard_hz = 10e3;
// The LimeSDR's noise floor within about 5 MHz of the LO reads up to 10 dB high and moves with the LO, so a step with its LO
// inside this strip prints a floor step at the seam.
constexpr double near_lo_strip_hz = 6e6;
// An RBW that would give more is coerced up.
constexpr std::int64_t max_trace_points = 32768;
constexpr double default_span_hz = 2e6;
constexpr double default_rbw_hz = 10e3;
constexpr double default_ref_level_dbfs = 0.0;
constexpr double default_display_range_db = 100.0;
constexpr double default_sweep_time_s = 0.1;
constexpr double min_sweep_time_s = 0.01;
constexpr double max_sweep_time_s = 600.0;
constexpr double default_frequency_hz = 100e6;
constexpr std::int64_t min_sweep_points = 1; // a narrow window holds few bins
constexpr std::int64_t default_sweep_points = 1001;
constexpr std::int64_t default_average_count = 10;
constexpr double default_gain_db = 30; // of a preset
constexpr double max_ppm = 1000;
// A fast iq rate must not flood the trace consumers.
constexpr double trace_min_interval_s = 1.0 / 30.0;
// Every sensor at most once per second of host clock.
constexpr double sensor_poll_interval_s = 1.0;
// The Lime's samples of the first few hundred us after a setFrequency still carry the retune, a floor up to 10 dB high.
constexpr long long settle_ns = 1'000'000;

// 0 is the chip's auto choice.
constexpr std::array<std::int64_t, 7> oversampling_ratios = {0, 1, 2, 4, 8, 16, 32};
// The setting's range (SoapyLMS7/Settings.cpp) and the floor activateStream uses (Streaming.cpp).
constexpr double calibrate_rx_min_hz = 2.5e6;
constexpr double calibrate_rx_max_hz = 120e6;

// SoapyPlutoSDR sends buffers of 4096 samples, one transfer each: above this rate the carrier has holes.
constexpr double plutosdr_tx_rate_hz = 2.5e6;
// Both directions share the USB link.
constexpr double tracking_rate_hz = 10e6;
// In samples. SoapyRTLSDR's own transfer of 131072 would hold every retune up by 55 ms.
constexpr std::size_t rtlsdr_transfer = 8192;
constexpr std::size_t rtlsdr_transfers = 64;
// Buffers that can still hold the previous LO after a retune: four queued ones and the one being filled.
constexpr std::size_t plutosdr_stale_buffers = 5;
// A group of this many bins, this far below the same group of the sweep before, has lost the transmitter's signal.
constexpr std::size_t lost_group_bins = 8;
constexpr float lost_step_db = 10;
// No buffer length: what a rate write left of the stream's.
constexpr std::size_t stale_buffer = ~std::size_t{0};

// In bins.
constexpr double enbw_rectangle = 1.0;
constexpr double enbw_hann = 1.5;
constexpr double enbw_blackman_harris = 2.0;
constexpr double enbw_flat_top = 3.77;

[[nodiscard]] inline double enbw_of(Window window) {
  switch(window) {
  case Window::rectangle:
    return enbw_rectangle;
  case Window::hann:
    return enbw_hann;
  case Window::blackman_harris:
    return enbw_blackman_harris;
  case Window::flat_top:
    return enbw_flat_top;
  }
  return enbw_rectangle;
}

// Equal when |lhs - rhs| <= abs + rel * |lhs|.
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;
[[nodiscard]] inline bool values_equal(double lhs, double rhs) {
  return std::abs(lhs - rhs) <= value_tolerance_abs + (value_tolerance_rel * std::abs(lhs));
}

// A device attribute or sensor that says it is on.
[[nodiscard]] inline bool attribute_on(std::string const &text) { return text == "true" || text == "1"; }

// libstdc++'s floating-point from_chars takes const char*, not an iterator.
[[nodiscard]] inline std::optional<double> parse_number(std::string const &text) {
  double value = 0;
  auto const result = std::from_chars(text.data(), text.data() + text.size(), value);
  return result.ec == std::errc{} ? std::optional<double>{value} : std::nullopt;
}

[[nodiscard]] inline std::optional<std::int64_t> parse_int(std::string const &text) {
  std::int64_t value = 0;
  auto const result = std::from_chars(text.data(), text.data() + text.size(), value);
  return result.ec == std::errc{} ? std::optional<std::int64_t>{value} : std::nullopt;
}

// What a driver's module does not say about its receivers.
struct DriverProfile {
  std::string_view driver{};                                     // of the address
  std::string_view label{};                                      // before the hardware's name, where that one alone says nothing
  double auto_rate_hz = std::numeric_limits<double>::infinity(); // the plugin chooses no higher one by itself
  std::optional<double> max_input_dbm{};                         // nothing without a documented one
  double lo_guard_hz = rfbench::plugins::soapy::lo_guard_hz;
  std::size_t in_flight = 0; // samples taken before a retune that are still on their way
  std::size_t queue = 0;     // samples a module without a stream time holds at most
  std::string_view gain_unit = "dB";
  std::string_view bias_tee{}; // the names of the settings
  std::string_view digital_agc{};
  bool mimo = false;          // one stream carries both receivers
  bool transmits = true;      // while it receives
  bool cached = false;        // the module answers with what it was told, not with what the device holds
  bool reference_rate = true; // reads back
};
[[nodiscard]] std::span<DriverProfile const> driver_profiles(); // in the order of discovery
[[nodiscard]] DriverProfile const &profile_of(std::string_view driver);

struct Bounds {
  double min = 0;
  double max = 0;
};
// The names as ids: lower case, other characters "_", a number after a repeated one.
[[nodiscard]] std::vector<std::string> unique_ids(std::vector<std::string> const &names);

// Held per receive channel; `base` is the id without the second receiver's prefix.
[[nodiscard]] bool is_receiver_control(std::string_view base);

[[nodiscard]] std::optional<Bounds> bounds_of(SoapyRangeList const &list);
[[nodiscard]] bool permits(SoapyRangeList const &ranges, double value);
// The value itself without ranges.
[[nodiscard]] double nearest_permitted(SoapyRangeList const &ranges, double value)
    RFBENCH_PRE(std::ranges::all_of(ranges, [](SoapyRange const &range) { return range.min <= range.max; }));
// `distance` below the window where the device tunes there, else above it.
[[nodiscard]] std::optional<double> lo_beside(SoapyRangeList const &tuning, double start, double stop, double distance)
    RFBENCH_PRE(start <= stop && distance >= 0);

// From a step's LO to its sub-window: clear of the noise near the LO when the rate allows.
[[nodiscard]] double lo_distance(double rate, double guard);

struct Derivation {
  double center = 0;
  double span = 0;
  double rbw = 0;  // what was asked, at most what the smallest FFT holds
  double lo = 0;   // the first step's LO when stepped
  double rate = 0; // the step rate when stepped
  double bandwidth = 0;
  std::int64_t fft_size = 0;
  bool stepped = false;      // the window is wider than one capture and is swept in LO steps
  bool span_coerced = false; // the fixed rate shrank the span to one capture
};

// Inclusive, the bins with centres inside the window; the one nearest its start when there is none.
struct CropIndices {
  std::size_t first = 0;
  std::size_t last = 0;
};

constexpr std::chrono::milliseconds running_interval{100}; // between two frames of one stepped sweep

// The LO sits lo_dist below each sub-window: the near-LO strip when the step rate holds it, else the guard.
struct SweepPlan {
  double start = 0;
  double stop = 0;
  double span = 0;
  std::size_t n_steps = 1;
  double lo_dist = 0;
  // Tracking: the tones of the steps with the LO below their sub-window, and of those with it above.
  Comb below{};
  Comb above{};
};

struct SweepStep {
  double start = 0;
  double stop = 0;
  double lo = 0;
};

struct Sensor {
  std::string id; // a mapped one or "status.<the device's name sanitized>"
  std::string name;
  bool is_channel = false; // read from the current RX channel's list rather than the global one
  SoapySensorInfo info;
  device::Value value; // monostate until one arrives
};

constexpr std::string_view second_receiver_prefix = "rx[2].";

// The AD9361's receiver of a channel, as libiio names it.
[[nodiscard]] inline std::string phy_channel(std::size_t channel) { return "voltage" + std::to_string(channel); }

// An on/off setting of the module.
struct Switch {
  device::Id id;
  std::string label;
  std::string setting;
  bool on = false;
};

struct Receiver {
  double gain = 0;
  std::map<std::string, double> element_gains; // by device element name
  std::string antenna;
  bool dc_offset_mode_auto = false; // true = automatic
  std::complex<double> dc_offset{};
  std::complex<double> iq_balance{};
  bool gain_mode_auto = false;     // AGC
  std::string agc_mode = "manual"; // ad9361-phy gain_control_mode
  std::optional<double> rssi;      // ad9361-phy
};

// `base` is the first receiver's id of the same control, `slot` the receiver's place in the stream.
struct Control {
  device::Id id;
  device::Id base;
  std::size_t slot = 0;
};

struct WriteState {
  std::vector<std::size_t> derived_entries; // results that are read back after the derivation
  std::vector<std::pair<std::size_t, std::int64_t>> oversampling_entries;
  std::vector<std::pair<std::size_t, bool>> gfir_entries;
  double center = 0; // the window the entries have moved it to
  double span = 0;
  double rbw_target = 0;        // the requested RBW; the resolved one reads back
  bool window_coerced = false;  // an inversion or a clamp: every window entry reads back coerced
  bool window_rejected = false; // a negative span: every window entry is rejected and nothing is sent
  bool window_touched = false;
  bool rate_touched = false; // the rate, the bandwidth or their autos
  bool rbw_touched = false;
  bool receiver_changed = false; // the stream was rebuilt on another channel set
  bool trace_changed = false;
  std::optional<std::size_t> output_on_entry; // a generator.output true entry: applied last, on the final rate
  // Its slot and the mode held before, for a refused derivation.
  std::optional<std::pair<std::size_t, bool>> tracking_entry;
  std::optional<std::pair<std::size_t, Window>> fft_window_entry;
  bool settings_moved = false; // a frequency, gain or antenna write: the buffered samples are stale
};

// Every method runs on the runner's one thread; only the generator has a thread of its own.
class SoapyDevice final : public device::Device {
public:
  SoapyDevice(std::unique_ptr<Soapy> sdr, std::string const &format, std::string driver_name, device::Host &host, device::Clock const &clock);
  ~SoapyDevice() override;
  SoapyDevice(SoapyDevice const &) = delete;
  SoapyDevice &operator=(SoapyDevice const &) = delete;

  device::Result<void> initialize(device::Progress &progress);

  // ponytail: only where it was tried; the bladeRF 2.0 and the USRPs receive on one channel at a time.
  [[nodiscard]] bool offers_mimo() const { return profile.mimo && num_channels >= 2; }

  [[nodiscard]] std::vector<std::size_t> stream_channels() const { return mimo ? std::vector<std::size_t>{0, 1} : std::vector<std::size_t>{channel}; }

  device::Schema schema() override { return built_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  [[nodiscard]] device::Result<void> start_stream();
  [[nodiscard]] device::Result<void> calibrate(device::Id const &action);
  void restart_run();
  [[nodiscard]] device::Result<void> acquire_run(device::Sink &sink);
  // generator.output false switches off where it stands, true is applied last.
  [[nodiscard]] device::WriteResult write_generator(std::size_t index, device::Id const &id, device::Value const &value, WriteState &state);
  void switch_output_on(WriteState &state, std::vector<device::WriteResult> &results);
  [[nodiscard]] device::Result<void> switch_generator_on();

  [[nodiscard]] std::expected<Derivation, std::string> derive_window(double center, double span, double rbw) const;
  [[nodiscard]] std::expected<Derivation, std::string> derive_with(double center, double span, double rbw, double guard_rbw) const
      RFBENCH_PRE(span >= 0 && rbw > 0);
  [[nodiscard]] std::expected<void, std::string> derive_rate(Derivation &derived, double guard, double rbw_rate) const;
  [[nodiscard]] std::expected<void, std::string> derive_fixed_rate(Derivation &derived, double guard, std::optional<Bounds> const &rates) const;
  void derive_bandwidth(Derivation &derived) const;
  [[nodiscard]] std::expected<void, std::string> derive_lo(Derivation &derived, double guard) const;
  static void derive_fft_size(Derivation &derived, double enbw, double rbw) RFBENCH_PRE(derived.rate > 0 && enbw > 0 && rbw > 0);
  [[nodiscard]] device::Result<void> apply_derivation(Derivation const &derived);
  // The receiver's part of it, while the output is paused.
  [[nodiscard]] device::Result<void> write_derivation(Derivation const &derived);
  [[nodiscard]] CropIndices crop_indices(double lo, double edge_start, double edge_stop) const
      RFBENCH_PRE(sample_rate > 0 && fft_size > 0 && edge_start <= edge_stop)
          RFBENCH_POST(out : out.first <= out.last && std::cmp_less(out.last, fft_size));
  [[nodiscard]] std::size_t frame_bin_count() const;
  [[nodiscard]] device::Result<void> apply_stream_settings();
  [[nodiscard]] device::Result<void> set_receive_bandwidth(std::size_t channel_index, double wanted);
  [[nodiscard]] device::Result<void> tune_receiver(std::size_t channel_index, double lo_hz);
  // The receive filter depends on the gain: held at its top while the filter is tuned.
  [[nodiscard]] device::Result<void> with_filter_gain(std::size_t channel_index, std::function<device::Result<void>()> const &tune)
      RFBENCH_PRE(tune != nullptr);
  [[nodiscard]] device::Result<void> setup_and_activate(bool activate) RFBENCH_PRE(stream == nullptr);
  [[nodiscard]] device::Result<void> teardown_stream();
  // One entry per stream channel, the unused second one null.
  [[nodiscard]] std::array<void *, 2> read_buffers(std::size_t offset = 0)
      RFBENCH_PRE(offset < read_buffer.size() && (!cs16 || cs16_buffer.size() == 2 * read_buffer.size()));
  // What was received before now is dropped.
  void mark_stale() RFBENCH_PRE(stream != nullptr);
  void drain_queue();
  // What the plutosdr's own buffers can still hold from before a write; 0 where they were made anew.
  [[nodiscard]] std::size_t queued_samples() const;
  [[nodiscard]] device::Result<void> send_held_settings(double lo_hz);
  void convert_cs16(std::size_t count) RFBENCH_PRE(count <= read_buffer.size() && 2 * count <= cs16_buffer.size());
  void prepare_trace();
  // For a driver that reports neither a stream time nor an overflow: samples were lost when the delivered stream time falls
  // behind the host's clock for good.
  void count_by_host_clock(double block_s);
  // True when the read completes a block.
  [[nodiscard]] bool accept_samples(StreamRead const &read);
  void deliver_block(device::Sink &sink);
  void read_ranges();
  void read_settings();
  void read_gains(std::size_t slot);
  void read_sensors();
  void read_receive_controls();
  device::Values changed_sensors(); // reads them all; a failed read keeps the last value
  void poll_sensors(device::Sink &sink);
  // A failed rebuild restores the previous channel set.
  [[nodiscard]] device::Result<void> switch_stream(std::size_t new_channel, bool both_channels);
  // Also reads again everything the new channel set reports.
  [[nodiscard]] device::Result<void> rebuild_stream();
  void build_schema();
  void add_streams(device::Schema &schema) const;
  // "" on a device with one receiver.
  [[nodiscard]] std::string receiver_label(std::size_t slot) const;
  [[nodiscard]] device::Value value_of_receiver(Receiver const &receiver, device::Id const &base) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Value value_of_reported(device::Id const &id) const;
  [[nodiscard]] device::Values const &provenance_now();
  // An error only when the stream could not be rebuilt.
  [[nodiscard]] device::Result<device::WriteResult> apply_change(std::size_t index, device::Id const &id, device::Value const &value,
                                                                 WriteState &state);
  [[nodiscard]] device::WriteResult write_window_entry(std::size_t index, device::Id const &id, device::Value const &value, WriteState &state);
  static device::WriteResult write_rbw(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_display_value(device::Id const &id, device::Value const &value);
  // Written to its receiver's channel only.
  [[nodiscard]] device::WriteResult write_receiver_control(Control const &control, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_gain(Control const &control, device::Value const &value);
  // On the element's own steps, which a module that caches does not report.
  [[nodiscard]] double gain_step_of(double wanted, SoapyRange const &range) const;
  [[nodiscard]] device::Result<void> snap_gains(std::size_t channel_index);
  [[nodiscard]] device::Result<void> keep_gain_mode(std::size_t channel_index);
  // The gain mode a module switches on.
  [[nodiscard]] std::string automatic_mode() const { return profile.driver.empty() || profile.driver == "plutosdr" ? "slow_attack" : "automatic"; }
  [[nodiscard]] device::WriteResult write_switch(Switch &entry, device::Value const &value);
  [[nodiscard]] device::WriteResult write_ppm(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_element_gain(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_antenna(Control const &control, device::Value const &value);
  [[nodiscard]] device::Result<device::WriteResult> write_receiver(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_trace_window(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_points(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_detector(device::Value const &value);
  [[nodiscard]] device::WriteResult write_trace_mode(device::Value const &value);
  [[nodiscard]] device::WriteResult write_average_count(device::Value const &value);
  [[nodiscard]] device::WriteResult write_sweep_time(device::Value const &value);
  [[nodiscard]] device::WriteResult write_sample_rate(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_bandwidth(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_auto(std::size_t index, device::Id const &flag_id, device::Value const &value, WriteState &state);
  static device::WriteResult write_oversampling(std::size_t index, device::Value const &value, WriteState &state);
  static device::WriteResult write_gfir(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_dc_offset_mode(Control const &control, device::Value const &value);
  // rf.dc_offset.* or rf.iq_balance.*
  [[nodiscard]] device::WriteResult write_correction(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_iq_tracking(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_agc_mode(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_freq_correction(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_clock_source(device::Value const &value);
  [[nodiscard]] device::WriteResult write_clock_reference_rate(device::Value const &value);
  void apply_receive_chain(WriteState &state, std::vector<device::WriteResult> &results);
  void apply_gfir(bool requested, device::WriteResult &result);
  // The passband follows the bandwidth the receiver holds; nothing while rf.gfir is off.
  [[nodiscard]] device::Result<void> write_gfir_passband();
  // Written again when the stream comes back to the channel.
  void remember_receive_setting(device::Id const &id, device::Value const &value);
  [[nodiscard]] std::string replay_receive_settings();
  [[nodiscard]] device::Result<std::optional<std::string>> write_attribute(std::string const &attribute, std::string const &text);
  // Success too where nothing is to derive.
  [[nodiscard]] device::Result<void> run_derivation(WriteState &state);
  void fill_derived(WriteState const &state, device::Values const &changes, device::Result<void> const &derivation,
                    std::vector<device::WriteResult> &results) const;
  [[nodiscard]] device::Values reported_values() const;
  void report_changes(device::WriteReport &report, device::Values const &before, bool stream_changed);
  // One slot per stream channel.
  void clear_trace_hold();
  [[nodiscard]] device::Frame make_iq_frame(std::size_t count, bool gap) RFBENCH_PRE(count <= read_buffer.size());
  // `until`: the sweep is under way and has come this far on the axis.
  [[nodiscard]] device::Frame make_trace_frame(std::span<PointAccumulator const> traces, std::string_view unit, std::optional<double> until)
      RFBENCH_PRE(!traces.empty() && traces.size() <= trace_holds.size());
  [[nodiscard]] device::Frame make_block_trace_frame(bool gap);
  [[nodiscard]] PointGrid frequency_grid() const RFBENCH_POST(grid : grid.count > 0);
  // The block of each stream channel.
  [[nodiscard]] std::vector<std::span<std::complex<float> const>> received() const {
    return mimo ? std::vector<std::span<std::complex<float> const>>{read_buffer, read_buffer2}
                : std::vector<std::span<std::complex<float> const>>{read_buffer};
  }
  // Valid until the next call.
  [[nodiscard]] Bins bins_of(std::span<std::complex<float> const> samples, double lo_hz)
      RFBENCH_PRE(samples.size() == fft_buffer.size() && sample_rate > 0);
  [[nodiscard]] std::size_t zero_span_blocks() const;
  void accumulate_zero_span(device::Sink &sink, bool gap) RFBENCH_PRE(sample_rate > 0 && fft_size > 0);
  [[nodiscard]] device::Result<void> acquire_stepped(device::Sink &sink);
  // Drops the stale samples. False: a stop ended the read.
  [[nodiscard]] device::Result<bool> read_step_block(device::Sink &sink);
  // close ends it with the cancellation, idle stops the hardware stream, pause keeps it running.
  [[nodiscard]] device::Result<void> finish_run(device::StopReason stop);
  [[nodiscard]] SweepPlan sweep_plan() const RFBENCH_POST(plan : plan.n_steps > 0 && plan.start <= plan.stop);
  [[nodiscard]] SweepStep step_of(SweepPlan const &plan, std::size_t step) const RFBENCH_PRE(step < plan.n_steps);
  [[nodiscard]] bool tracking() const { return generator != nullptr && generator->is_tracking(); }
  // The tracked tones are periodic in the block, so a tracking sweep takes no window.
  [[nodiscard]] Window effective_window() const { return tracking() ? Window::rectangle : window; }
  // The transmitter must get its samples in time.
  [[nodiscard]] bool rate_limited_by_output() const { return driver_key == "PlutoSDR" && output_runs(); }
  [[nodiscard]] bool output_runs() const { return generator != nullptr && (switching_on || generator->is_on() || generator->is_tracking()); }
  // The lowest rate the Lime tunes with. The output's frequency can move below 30 MHz while the rate stands.
  [[nodiscard]] double lowest_rate_for(double window_start, double guard) const;
  // Short on the plutosdr, so that the stale samples of a retune pass quickly; 0 keeps the driver's own.
  [[nodiscard]] std::size_t wanted_buffer() const;
  // SoapyPlutoSDR gives a receive stream its own buffer length again at every rate write: one set up with a short one is set up
  // anew before the next acquisition.
  void forget_stream_buffer() {
    if(stream_buffer != 0) {
      stream_buffer = stale_buffer;
    }
  }
  [[nodiscard]] device::Result<void> derive_again();
  // False: a stop ended the step.
  [[nodiscard]] device::Result<bool> sweep_step(std::size_t step, SweepPlan const &plan, device::Sink &sink, std::vector<PointAccumulator> &traces);
  [[nodiscard]] device::Frame make_stepped_trace_frame(std::span<PointAccumulator const> traces, std::optional<double> until);

  std::unique_ptr<Soapy> sdr;
  device::Host &host;
  std::unique_ptr<Generator> generator; // after sdr, so it goes first; null without a TX channel
  bool reported_output = false;         // what the clients were last told, so a fault is reported once
  // The values from before an action that moved some: the next acquisition reports them.
  std::optional<device::Values> unreported;
  // A receiver that stands still (an AD9361 outside `fdd`) repeats one value.
  std::complex<float> repeated{};
  std::size_t repeated_samples = 0;
  std::string receiver_fault;
  void watch_for_constant(device::Sink &sink, std::size_t count);
  std::string reported_fault;
  std::uint64_t reported_underruns = 0;

  std::string stream_format;
  bool cs16 = false;
  std::string driver;
  DriverProfile const &profile;
  bool held_settings_sent = false;

  std::string driver_key;
  std::string hardware_key;
  std::string serial;
  std::string name;
  std::size_t num_channels = 1;
  SoapyRangeList frequency_range;
  SoapyRangeList sample_rate_range;
  SoapyRangeList bandwidth_range;
  SoapyRange gain_range;
  std::vector<std::string> gain_elements;
  std::vector<std::string> gain_ids;                  // sanitized, parallel to gain_elements
  std::vector<SoapyRange> gain_element_ranges;        // parallel to gain_elements
  std::map<std::string, std::string> gain_id_to_name; // sanitized "gain.<x>" id -> device name
  std::vector<std::string> antennas;
  std::vector<std::string> antenna_ids;                  // sanitized, parallel to antennas
  std::map<std::string, std::string> antenna_id_to_name; // sanitized id -> device name
  std::map<std::string, std::string> antenna_name_to_id; // device name -> sanitized id (unique_ids keeps collisions apart)

  std::size_t channel = 0;
  double frequency = 0;   // rf.frequency: the first step's LO when stepped
  double tuned_lo_hz = 0; // where the receiver was last tuned
  double sample_rate = 0;
  double bandwidth = 0;
  std::array<Receiver, 2> receivers; // one per stream channel

  // Lime, except where another driver is named.
  bool has_dc_offset_mode = false;
  bool has_dc_offset = false;
  bool has_iq_balance = false;
  bool has_gain_mode = false;
  bool has_ppm = false;
  double ppm = 0;
  std::vector<Switch> switches;
  bool has_clocking = false;
  std::vector<std::string> clock_sources;
  std::string clock_source;
  double reference_clock_rate_hz = 0;
  double master_clock_rate_hz = 0;
  bool has_oversampling = false;
  std::int64_t oversampling = 0; // 0 = auto
  bool has_gfir = false;
  bool gfir_on = false;
  bool has_calibrate_rx = false;
  // The Pluto's libiio attributes (over ip: only)
  bool pluto_dc_offset_mode = false; // bb_dc_offset_tracking_en
  bool bb_dc_offset_tracking = false;
  std::optional<bool> iq_tracking;      // quadrature_tracking_en
  bool freq_correction_present = false; // xo_correction
  double freq_correction_value = 0;     // in the attribute's own unit
  bool rssi_present = false;
  bool agc_libiio = false; // gain_control_mode, all four choices
  // With an auto off, the fixed value is the setting.
  bool sample_rate_auto = true;
  bool bandwidth_auto = true;
  double fixed_sample_rate = 0;
  double fixed_bandwidth = 0;
  std::optional<std::string> hw_serial;
  std::optional<std::string> fw_version;
  // As last written on each channel, under the first receiver's ids; the GFIR LPF is one for all of them.
  std::map<std::size_t, device::Values> receive_settings;
  std::optional<bool> wanted_gfir;
  std::vector<Sensor> sensors;
  // The minimum marks "never polled", so the first acquire's poll is due.
  std::chrono::steady_clock::time_point last_sensor_poll = std::chrono::steady_clock::time_point::min();
  device::Clock const &clock;

  // The LO, the rate and the FFT size derive from them.
  double center_hz = default_frequency_hz;
  double span_hz = default_span_hz;
  double rbw_target_hz = default_rbw_hz;      // as requested; the resolved one reads back
  double sweep_time_s = default_sweep_time_s; // zero span only

  double ref_level = default_ref_level_dbfs;
  double display_range = default_display_range_db;

  std::int64_t fft_size = 0;
  Window window = Window::flat_top;
  bool stepped = false; // the window is wider than one capture and is swept in LO steps
  bool switching_on = false;
  std::size_t stream_buffer = 0; // the length the receive stream was set up with
  std::size_t stale_samples = 0; // to drop, of a driver without a stream time
  std::size_t block_fill = 0;    // samples of the block being read

  std::int64_t points = default_sweep_points;
  std::string detector = "peak";
  std::string trace_mode = "clear_write";
  std::int64_t average_count = default_average_count;

  // Restarted with the settings sequence or a mode write; one slot per stream channel.
  std::array<TraceHold, 2> trace_holds;

  // Restarted with the settings sequence.
  std::vector<PointAccumulator> zero_span_traces; // one per stream channel; empty between sweeps
  std::size_t zero_span_taken = 0;                // blocks of the sweep under way, of zero_span_total
  std::size_t zero_span_total = 0;
  double zero_span_shown_s = 0; // where the last running frame ended
  bool zero_span_gap = false;

  // A frame made from a clipped block carries `overload`.
  bool block_clipped = false;
  bool zero_span_clipped = false;
  std::chrono::system_clock::time_point sweep_started;
  bool step_clipped = false;
  // The bin group levels of every step of the sweep before.
  std::vector<std::vector<float>> tracked_levels;

  void *stream = nullptr;
  bool stream_active = false;
  bool stream_died = false; // the last read failed or stalled, and no sample came since
  int dead_runs = 0;        // the acquire calls that failed since then
  bool mimo = false;        // one stream on both RX channels
  [[nodiscard]] std::size_t block_size() const { return static_cast<std::size_t>(fft_size); }
  std::vector<std::complex<float>> read_buffer;
  std::vector<std::complex<float>> read_buffer2; // the second channel's
  std::vector<std::int16_t> cs16_buffer;         // interleaved I/Q
  std::vector<std::int16_t> cs16_buffer2;        // the second channel's
  std::vector<std::complex<float>> fft_buffer;
  std::vector<float> spectrum; // the last block's
  std::vector<float> window_coefficients;
  double window_gain = 1.0; // the sum of window_coefficients

  std::uint64_t settings_sequence = 1;
  std::uint64_t stream_sequence = 0; // the settings sequence the current iq run started under
  double iq_time_s = 0;              // x of the next iq block, in s from the stream start
  bool gap_pending = false;
  double last_trace_s = -trace_min_interval_s;
  long long expected_time_ns = 0; // of the next block
  bool have_stream_time = false;  // the driver reports a stream time
  // For a driver without a stream time; see count_by_host_clock.
  std::optional<std::chrono::steady_clock::time_point> host_origin;
  double host_stream_s = 0; // stream time delivered since the origin
  double host_least_lag_s = 0;
  long long stale_before_ns = 0; // drop the blocks before this stream time
  device::Values provenance;     // built once per settings sequence
  bool provenance_valid = false;

  device::Schema built_schema;
};

} // namespace rfbench::plugins::soapy

#endif
