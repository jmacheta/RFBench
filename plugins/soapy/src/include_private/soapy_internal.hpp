#ifndef RFBENCH_PLUGIN_SOAPY_INTERNAL_HPP
#define RFBENCH_PLUGIN_SOAPY_INTERNAL_HPP

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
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
#include "rfbench/plugins/soapy/soapy_api.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"

// The soapy plugin's internal interface: the SoapyDevice class, the structs and constants the derive, the schema and the
// acquire run through, and the helpers that more than one source file shares; everything else stays file-local.

namespace rfbench::plugins::soapy {

using std::views::enumerate;
using std::views::iota;

// The usable band of one capture: this fraction of the sample rate, below the anti-alias roll-off.
constexpr double usable_band_fraction = 0.8;
// The LO guard in resolution bins of the requested RBW: at least twice the widest main-lobe half-width of the supported
// windows (Blackman-Harris, 4 bins), with the power-of-two rounding of the FFT size between.
constexpr int lo_guard_bins = 8;
// The LO guard's fixed part, in Hz, whatever the RBW: the DC spike's skirt of the LimeSDR stays above the noise floor
// this far from the LO (measured 2026-12-12).
constexpr double lo_guard_hz = 150e3;
// The near-LO strip of a stepped sweep: the LimeSDR's measured noise floor within about 5 MHz of the LO is biased by up
// to ~10 dB against the floor farther away, and it moves with the LO, so a step whose LO sits inside the strip prints a
// floor step at the seam (measured 2026-12-12). Each step's LO is therefore placed at least this far below its
// sub-window — but never so far that the sub-window would vanish, so a low step rate (the plutosdr's 8 MS/s) keeps the
// ordinary guard.
constexpr double near_lo_strip_hz = 6e6;
// The cap on the points of one trace frame: an RBW that would give more is coerced up to the smallest that fits, so a
// very wide window at a fine RBW cannot flood a consumer with points.
constexpr std::int64_t max_trace_points = 32768;
// The sweep window and the RBW the open starts at: the device's frequency as the center, span 2 MHz, RBW 10 kHz. The
// display defaults are plugin-side.
constexpr double default_span_hz = 2e6;
constexpr double default_rbw_hz = 10e3;
constexpr double default_ref_level_dbfs = 0.0;
constexpr double default_display_range_db = 100.0;
// The zero-span sweep time the open starts at and the range of sweep_time: one sweep of the power envelope.
constexpr double default_sweep_time_s = 0.1;
constexpr double min_sweep_time_s = 0.01;
constexpr double max_sweep_time_s = 600.0;
// The 100 MHz the plugin falls back to: the center the window starts at before the open places it around the LO it
// reads, and the value an out-of-range frequency read is replaced with.
constexpr double default_frequency_hz = 100e6;
// The sweep-points range of sweep.points: a request outside it is coerced to the nearest limit, and the default is the
// point count a fresh device shows.
constexpr std::int64_t min_sweep_points = 101;
constexpr std::int64_t default_sweep_points = 1001;
// The slowest trace rate: one trace frame per 1/30 s of stream time, so a fast iq rate does not flood the trace
// consumers. The iq frames stay complete.
constexpr double trace_min_interval_s = 1.0 / 30.0;
// The sensor poll interval: at most one read of every sensor per second of host clock; the values that differ go to
// Sink::changed, and no settings sequence rises.
constexpr double sensor_poll_interval_s = 1.0;
// The samples the Lime captures in the first few hundred us after the stream time read behind a setFrequency still carry
// the retune, a floor up to 10 dB high (measured 2026-12-22); 1 ms covers it.
constexpr long long settle_ns = 1'000'000;

// The sample-rate ratios the Lime's OVERSAMPLING setting takes; the value 0 is the chip's auto choice.
constexpr std::array<std::int64_t, 7> oversampling_ratios = {0, 1, 2, 4, 8, 16, 32};
// The CALIBRATE_RX bandwidth bounds: the setting's range (SoapyLMS7/Settings.cpp:976-979), the floor the one
// activateStream itself uses (Streaming.cpp:249).
constexpr double calibrate_rx_min_hz = 2.5e6;
constexpr double calibrate_rx_max_hz = 120e6;

// The highest rate at which the plutosdr's transmitter gets its samples in time: SoapyPlutoSDR sends buffers of 4096
// samples one transfer each, and above this rate the carrier has holes (measured 2026-12-24).
constexpr double plutosdr_tx_rate_hz = 2.5e6;
// The rate of a LimeSDR's tracking sweep: both directions on the USB link.
constexpr double lime_tracking_rate_hz = 10e6;
// The buffers of the plutosdr's receive stream that can still hold the previous LO after a retune: four queued ones and
// the one being filled.
constexpr std::size_t plutosdr_stale_buffers = 5;
// A group of this many neighbouring bins of a tracking step, this far below the same group of the sweep before, has
// lost the signal the transmitter sends.
constexpr std::size_t lost_group_bins = 8;
constexpr float lost_step_db = 10;
// No buffer length: what a rate write left of the stream's.
constexpr std::size_t stale_buffer = ~std::size_t{0};

// The equivalent noise bandwidth of the supported windows in bins.
constexpr double enbw_rectangle = 1.0;
constexpr double enbw_hann = 1.5;
constexpr double enbw_blackman_harris = 2.0;

// The equivalent noise bandwidth of a window in bins.
[[nodiscard]] inline double enbw_of(Window window) {
  switch(window) {
  case Window::rectangle:
    return enbw_rectangle;
  case Window::hann:
    return enbw_hann;
  case Window::blackman_harris:
    return enbw_blackman_harris;
  }
  return enbw_rectangle;
}

// Two reals are equal for the applied-or-coerced decision when |lhs - rhs| <= abs + rel * |lhs| (the fsh plugin's
// tolerance).
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;
[[nodiscard]] inline bool values_equal(double lhs, double rhs) {
  return std::abs(lhs - rhs) <= value_tolerance_abs + (value_tolerance_rel * std::abs(lhs));
}

// A number out of a device answer: the value, or nothing when the text is not a number. The libstdc++ floating-point
// from_chars takes const char*, so the text's own pointer pair is passed.
[[nodiscard]] inline std::optional<double> parse_number(std::string const &text) {
  double value = 0;
  auto const result = std::from_chars(text.data(), text.data() + text.size(), value);
  return result.ec == std::errc{} ? std::optional<double>{value} : std::nullopt;
}

// An integer out of a device answer: the value, or nothing when the text is not an integer.
[[nodiscard]] inline std::optional<std::int64_t> parse_int(std::string const &text) {
  std::int64_t value = 0;
  auto const result = std::from_chars(text.data(), text.data() + text.size(), value);
  return result.ec == std::errc{} ? std::optional<std::int64_t>{value} : std::nullopt;
}

// The overall bounds of a range list, or nothing when the list is empty (a write is then rejected).
struct Bounds {
  double min = 0;
  double max = 0;
};
[[nodiscard]] std::optional<Bounds> bounds_of(SoapyRangeList const &list);

// The LO, sample rate, bandwidth and FFT size one window and RBW derive.
struct Derivation {
  bool ok = false;
  std::string rejection; // why the window entries are rejected, when the derivation cannot place the window
  double center = 0;     // the window the derivation ran on
  double span = 0;
  double lo = 0;             // the LO frequency; the first step's LO when the window is stepped
  double rate = 0;           // the sample rate; the step rate when the window is stepped
  double bandwidth = 0;      // the analogue bandwidth that follows the rate
  std::int64_t fft_size = 0; // the FFT size the RBW sets
  bool stepped = false;      // the window is wider than one capture and is swept in LO steps
  bool span_coerced = false; // the fixed rate shrank the span to one capture
};

// The FFT bin indices of one crop: `first` and `last` (inclusive) are the indices whose centres lie inside the window
// edges; a window that holds no bin centre delivers the single index nearest its start.
struct CropIndices {
  std::size_t first = 0;
  std::size_t last = 0;
};

// The geometry one stepped sweep runs with: the window's edges, its span, the LO step count and the distance the LO
// sits below each sub-window — the near-LO strip when the step rate holds it, else the guard.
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

// One step of the sweep: its sub-window and the LO outside it.
struct SweepStep {
  double start = 0;
  double stop = 0;
  double lo = 0;
};

// Which edge of the sweep window a write entry names.
enum class WindowEdge { start, stop, center, span };

// One sensor the device lists: its schema id, its device name and info, and its last value.
struct Sensor {
  std::string id;          // the schema id: a mapped one or "status.<the device's name sanitized>"
  std::string name;        // the device's sensor key
  bool is_channel = false; // read from the current RX channel's list rather than the global one
  SoapySensorInfo info;    // the device's sensor_info answer
  device::Value value;     // the last read value; monostate until one arrives
};

// One accepted sweep.start/stop/center/span entry: its slot in the write's results, the value as written, and the edge.
struct WindowEntry {
  std::size_t index = 0;
  double wanted = 0;
  WindowEdge kind = WindowEdge::start;
};

// The ids of the second receiver's controls carry this prefix in front of the first receiver's id.
constexpr std::string_view second_receiver_prefix = "rx[2].";

// The controls each receiver channel holds for itself, as the device reads them back.
struct Receiver {
  double gain = 0;
  std::map<std::string, double> element_gains; // by device element name
  std::string antenna;
  bool dc_offset_mode_auto = false; // the DC offset mode: true = automatic
  std::complex<double> dc_offset{};
  std::complex<double> iq_balance{};
  bool gain_mode_auto = false; // the gain mode (AGC) through the module
};

// One control of one receiver that a write entry names: its schema id, the first receiver's id of the same control, and
// the receiver's place in the stream.
struct Control {
  device::Id id;
  device::Id base;
  std::size_t slot = 0;
};

// The state one write accumulates while its entries are applied in request order: the window and RBW entries the
// derivation runs on, the channel and trace flags, and the entries whose results the derivation fills in.
struct WriteState {
  std::vector<WindowEntry> window_entries;
  std::vector<std::size_t> rbw_entries;
  std::vector<std::pair<std::size_t, std::int64_t>> points_entries; // the accepted sweep.points entries: index, the request
  // The rate, bandwidth and auto entries the derivation applies, and the receive-chain entries applied after it: index,
  // the request.
  std::vector<std::pair<std::size_t, double>> rate_entries;
  std::vector<std::pair<std::size_t, double>> bandwidth_entries;
  std::vector<std::pair<std::size_t, bool>> auto_entries;
  std::vector<std::pair<std::size_t, std::int64_t>> oversampling_entries;
  std::vector<std::pair<std::size_t, bool>> gfir_entries;
  double center = 0; // the window the entries have moved it to
  double span = 0;
  double rbw_target = 0;        // the requested RBW; the resolved one reads back
  bool window_coerced = false;  // an inversion or a clamp: every window entry reads back coerced
  bool window_rejected = false; // a negative span: every window entry is rejected and nothing is sent
  bool window_touched = false;
  bool rbw_touched = false;
  bool receiver_changed = false; // the stream was rebuilt on another channel set
  bool trace_changed = false;
  std::optional<std::size_t> output_on_entry; // a generator.output true entry: applied last, on the final rate
  // A generator.tracking entry that changed the mode: its slot and the mode held before, for a refused derivation.
  std::optional<std::pair<std::size_t, bool>> tracking_entry;
  bool settings_moved = false; // a frequency, gain or antenna write: the buffered samples are stale
};

// The device: one SoapySDR RX stream delivered as an iq and a trace stream, and the generator. Every method runs on the
// runner's one thread; only the generator has a thread of its own.
class SoapyDevice final : public device::Device {
public:
  SoapyDevice(std::unique_ptr<Soapy> sdr, std::string const &format, std::string driver_name, device::Clock const *clock);
  ~SoapyDevice() override;
  SoapyDevice(SoapyDevice const &) = delete;
  SoapyDevice &operator=(SoapyDevice const &) = delete;

  device::Result<void> initialize(device::Progress &progress);

  // The maximum safe input level of the driver's SDR in dBm; nothing for a driver without a documented one.
  [[nodiscard]] std::optional<double> max_input_level_dbm() const;

  // Both receivers at once are offered on the Lime with two RX channels: the driver gate the schema uses for
  // max_input_level and the channel count the feature needs.
  [[nodiscard]] bool offers_mimo() const;

  // The RX channels the stream runs on: both {0, 1}, or the selected one.
  [[nodiscard]] std::vector<std::size_t> stream_channels() const { return mimo ? std::vector<std::size_t>{0, 1} : std::vector<std::size_t>{channel}; }

  device::Schema schema() override { return built_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

  device::Host *host = nullptr; // for the warnings of a running acquisition

private:
  device::Result<void> start_stream();
  device::Result<void> acquire_run(device::Sink &sink);
  // The generator's entries of a write; generator.output false switches off where it stands, true is applied last.
  [[nodiscard]] device::WriteResult write_generator(std::size_t index, device::Id const &id, device::Value const &value, WriteState &state);
  void switch_output_on(WriteState &state, std::vector<device::WriteResult> &results);
  [[nodiscard]] device::Result<void> switch_generator_on();

  // The derivation: the window, the LO outside it, the rate, the bandwidth and the FFT size the RBW sets.
  [[nodiscard]] Derivation derive_window(double center, double span, double rbw) const;
  [[nodiscard]] bool derive_rate(Derivation &derived, double guard, double rbw_rate) const;
  void derive_bandwidth(Derivation &derived) const;
  [[nodiscard]] bool derive_lo(Derivation &derived, double guard) const;
  static void derive_fft_size(Derivation &derived, double enbw, double rbw);
  [[nodiscard]] bool apply_derivation(Derivation const &derived, std::string &error_message);
  [[nodiscard]] CropIndices crop_indices(double lo, double edge_start, double edge_stop) const;
  [[nodiscard]] std::size_t frame_bin_count() const;
  // The stream and its buffers.
  [[nodiscard]] device::Result<void> apply_stream_settings();
  [[nodiscard]] device::Result<void> set_receive_bandwidth(std::size_t channel_index, double wanted);
  [[nodiscard]] device::Result<void> tune_receiver(std::size_t channel_index, double lo_hz);
  // Runs a call that may tune the receive filter with the gain that filter depends on held at its top.
  [[nodiscard]] device::Result<void> with_filter_gain(std::size_t channel_index, std::function<device::Result<void>()> const &tune);
  [[nodiscard]] device::Result<void> setup_and_activate(bool activate);
  [[nodiscard]] device::Result<void> teardown_stream();
  // The read's buffer list: one entry per stream channel, the unused second entry null.
  [[nodiscard]] std::array<void *, 2> read_buffers(std::size_t offset = 0);
  // Dates the samples of the old settings: the blocks before this stream time are dropped.
  void mark_stale();
  // Converts the first `count` samples of the CS16 read buffers into the float buffers.
  void convert_cs16(std::size_t count);
  void prepare_trace();
  // For a driver that reports neither a stream time nor an overflow: samples were lost when the delivered stream time
  // falls behind the host's clock for good; sets the gap and moves the iq time by the loss.
  void count_by_host_clock(double block_s);
  // One block's delivery of the iq run: the cs16 conversion, the driver clock's jump, the stale drop, the frames.
  void deliver_block(device::Sink &sink, StreamRead const &read);
  // The device state read back from the device (soapy_device.cpp).
  void read_ranges();
  void read_settings();
  void read_gains(std::size_t slot);
  // The receive controls: the reads at open and by read, the sensor refresh and poll, the action.
  void read_sensors();
  void read_receive_controls();
  void refresh_sensors();
  void poll_sensors(device::Sink &sink);
  // Moves the stream to another channel set; a failed rebuild restores the previous one.
  [[nodiscard]] device::Result<void> switch_stream(std::size_t new_channel, bool both_channels);
  // The stream rebuild a receiver write runs: the stream is set up again on the channels it now runs on and everything
  // the new channel set reports is re-read.
  [[nodiscard]] device::Result<void> rebuild_stream();
  // The schema and the values (schema.cpp).
  void build_schema();
  void add_streams(device::Schema &schema) const;
  // The name of one stream channel: its receiver and antenna, "" on a device with one receiver.
  [[nodiscard]] std::string receiver_label(std::size_t slot) const;
  [[nodiscard]] device::Value value_of_receiver(Receiver const &receiver, device::Id const &base) const;
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  // The values the device reports or the derivation shows: the rf.*, the gain and its elements, the antenna, the
  // receiver, the FFT size and window, and the info values read at open.
  [[nodiscard]] device::Value value_of_reported(device::Id const &id) const;
  [[nodiscard]] device::Values provenance_now();
  // The write of one entry, dispatched by what the entry is; each returns what the device did with it, and the channel
  // write propagates the failure of its rebuild (read_write.cpp).
  [[nodiscard]] device::Result<device::WriteResult> apply_change(std::size_t index, device::Id const &id, device::Value const &value,
                                                                 WriteState &state);
  [[nodiscard]] device::WriteResult write_window_entry(std::size_t index, device::Id const &id, device::Value const &value, WriteState &state);
  static device::WriteResult write_rbw(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_display_value(device::Id const &id, device::Value const &value);
  // One control of one receiver (write_receiver.cpp): written to its channel only and read back from it.
  [[nodiscard]] device::WriteResult write_receiver_control(Control const &control, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_gain(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_element_gain(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_antenna(Control const &control, device::Value const &value);
  device::Result<device::WriteResult> write_receiver(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_trace_window(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_points(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_detector(device::Value const &value);
  [[nodiscard]] device::WriteResult write_trace_mode(device::Value const &value);
  [[nodiscard]] device::WriteResult write_average_count(device::Value const &value);
  [[nodiscard]] device::WriteResult write_sweep_time(device::Value const &value);
  // The receive-control writes: the rate, bandwidth and auto entries run through the derivation; the receive-chain
  // entries stamp the stale samples; the oversampling and GFIR entries are applied after the derivation in the same
  // write.
  [[nodiscard]] device::WriteResult write_sample_rate(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_bandwidth(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_auto(std::size_t index, device::Id const &flag_id, device::Value const &value, WriteState &state);
  static device::WriteResult write_oversampling(std::size_t index, device::Value const &value, WriteState &state);
  static device::WriteResult write_gfir(std::size_t index, device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_dc_offset_mode(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_dc_offset_component(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_iq_balance_component(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_iq_tracking(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_agc_mode(Control const &control, device::Value const &value);
  [[nodiscard]] device::WriteResult write_freq_correction(device::Value const &value, WriteState &state);
  [[nodiscard]] device::WriteResult write_clock_source(device::Value const &value);
  [[nodiscard]] device::WriteResult write_clock_reference_rate(device::Value const &value);
  // The result filling of the rate, bandwidth and auto entries after the derivation (write_window.cpp), and the
  // receive-chain writes that follow it (write_receiver.cpp).
  void fill_rate_results(WriteState const &state, std::vector<device::WriteResult> &results, bool derived_ok, std::string const &derive_error) const;
  void fill_bandwidth_results(WriteState const &state, std::vector<device::WriteResult> &results, bool derived_ok,
                              std::string const &derive_error) const;
  void fill_auto_results(WriteState const &state, std::vector<device::WriteResult> &results) const;
  void apply_receive_chain(WriteState &state, std::vector<device::WriteResult> &results);
  void apply_gfir(bool requested, device::WriteResult &result);
  // While rf.gfir is on, writes its passband again with the bandwidth the receiver holds (derive.cpp).
  [[nodiscard]] device::Result<void> write_gfir_passband();
  // The settings written on each channel, written again when the stream comes back to it (write_receiver.cpp).
  void remember_receive_setting(device::Id const &id, device::Value const &value);
  [[nodiscard]] std::string replay_receive_settings();
  [[nodiscard]] device::Result<std::optional<std::string>> write_attribute(std::string const &attribute, std::string const &text);
  // The derivation and the result filling that follows the entries (write_window.cpp).
  bool run_derivation(WriteState &state, std::string &derive_error);
  void fill_window_results(WriteState const &state, std::vector<device::WriteResult> &results, bool derived_ok,
                           std::string const &derive_error) const;
  void fill_rbw_results(WriteState const &state, std::vector<device::WriteResult> &results, bool derived_ok, std::string const &derive_error);
  void fill_points_results(WriteState const &state, std::vector<device::WriteResult> &results);
  void report_changes(device::WriteReport &report, device::Values const &before, bool stream_changed);
  // The trace hold, average and frames (acquire.cpp). The hold and average state has one slot per stream channel.
  void clear_trace_hold();
  void apply_trace_mode(std::vector<float> &values, std::size_t slot);
  void average_frame(std::vector<float> &values, std::size_t slot);
  [[nodiscard]] device::Frame make_iq_frame(std::size_t count, bool gap);
  [[nodiscard]] device::Frame make_trace_frame(std::size_t count, bool gap);
  // The block's FFT magnitude in dBFS: window, radix-2, fft-shift — the front half of the trace frame, shared with the
  // zero-span sweep's envelope.
  [[nodiscard]] std::vector<float> trace_magnitude(std::size_t count, std::span<std::complex<float> const> samples);
  // The blocks one zero-span sweep accumulates: the sweep time in blocks of the current rate and FFT size.
  [[nodiscard]] std::size_t zero_span_blocks() const;
  // One fresh block's delivery of the zero-span run: its level at the center feeds the sweep's envelope, and at the
  // sweep's end the frame goes out and the accumulation restarts.
  void accumulate_zero_span(device::Sink &sink, std::size_t count, bool gap);
  [[nodiscard]] device::Result<void> acquire_stepped(device::Sink &sink);
  // One stepped sweep's block read: the stop is seen between the reads, the stale samples dropped. The sample count on
  // success; `dropped` says a stop ended the read; the error carries readStream's failure.
  [[nodiscard]] device::Result<std::size_t> read_step_block(device::Sink &sink, bool &dropped);
  // The stop's end of a run: close ends it with the cancellation, idle stops the hardware stream, pause keeps it
  // running.
  [[nodiscard]] device::Result<void> finish_run(device::StopReason stop);
  [[nodiscard]] SweepPlan sweep_plan() const;
  [[nodiscard]] SweepStep step_of(SweepPlan const &plan, std::size_t step) const;
  // The sweep follows the transmitter.
  [[nodiscard]] bool tracking() const { return generator != nullptr && generator->is_tracking(); }
  // The window of the FFT: the tracked tones are periodic in the block, so a tracking sweep takes none.
  [[nodiscard]] Window effective_window() const { return tracking() ? Window::rectangle : window; }
  // The rate must stay where the transmitter gets its samples: the output is on, about to be, or tracking.
  [[nodiscard]] bool rate_limited_by_output() const {
    return driver_key == "PlutoSDR" && generator != nullptr && (switching_on || generator->is_on() || generator->is_tracking());
  }
  // The samples of one buffer of the plutosdr's receive stream in a stepped sweep, short enough that the stale ones of a
  // retune pass quickly; 0 keeps the driver's own.
  [[nodiscard]] std::size_t wanted_buffer() const;
  // SoapyPlutoSDR gives a receive stream its own buffer length again at every rate write: a stream set up with a short
  // one is set up anew before the next acquisition.
  void forget_stream_buffer() {
    if(stream_buffer != 0) {
      stream_buffer = stale_buffer;
    }
  }
  // Derives the window the plugin holds again and takes it over.
  [[nodiscard]] device::Result<void> derive_again();
  // One step of the sweep: its LO placed outside the sub-window, the block read and its FFT cropped to the sub-window,
  // appended to the frame's bins, the step's progress to the sink. `dropped` says a stop ended the step; the error
  // carries set_frequency's or the read's failure.
  [[nodiscard]] device::Result<void> sweep_step(std::size_t step, SweepPlan const &plan, device::Sink &sink, std::vector<std::vector<float>> &bins,
                                                bool &dropped);
  [[nodiscard]] device::Frame make_stepped_trace_frame(double start, double stop, std::vector<std::vector<float>> bins);

  std::unique_ptr<Soapy> sdr;
  std::unique_ptr<Generator> generator; // after sdr, so it goes first; null without a TX channel
  bool reported_output = false;         // what the clients were last told, so a fault is reported once
  // A receiver whose radio stands still (an AD9361 outside `fdd`) repeats one value: the samples it has repeated, and
  // the status.receiver_fault text the clients were last told.
  std::complex<float> repeated{};
  std::size_t repeated_samples = 0;
  std::string receiver_fault;
  void watch_for_constant(device::Sink &sink, std::size_t count);
  std::string reported_fault; // the generator.fault the clients were last told
  std::uint64_t reported_underruns = 0;

  // The RX wire format this device sets up; the CS16 path converts the module's int16 blocks by cs16_full_scale.
  std::string stream_format;
  bool cs16 = false;
  std::string driver; // the SoapySDR driver the device was made with; it selects max_input_level

  // Identity and ranges, read at open
  std::string driver_key;
  std::string hardware_key;
  std::string serial;
  std::string name;
  std::size_t num_channels = 1;
  SoapyRangeList frequency_range;
  SoapyRangeList sample_rate_range;
  SoapyRangeList bandwidth_range;
  SoapyRange gain_range;
  std::vector<std::string> gain_elements;                // the device's element names, in order
  std::vector<std::string> gain_ids;                     // their sanitized ids, parallel to gain_elements
  std::vector<SoapyRange> gain_element_ranges;           // parallel to gain_elements
  std::map<std::string, std::string> gain_id_to_name;    // sanitized "gain.<x>" id -> device name
  std::vector<std::string> antennas;                     // the device's antenna names
  std::vector<std::string> antenna_ids;                  // their sanitized ids, parallel to antennas
  std::map<std::string, std::string> antenna_id_to_name; // sanitized id -> device name
  std::map<std::string, std::string> antenna_name_to_id; // device name -> sanitized id (unique_ids keeps collisions apart)

  // the settings, read back from the device
  std::size_t channel = 0;
  double frequency = 0;
  double sample_rate = 0;
  double bandwidth = 0;
  std::array<Receiver, 2> receivers; // one per stream channel

  // The receive controls the device carries, read back at open and by read
  bool has_dc_offset_mode = false; // the device's DC offset mode (Lime, through SoapySDR)
  bool has_dc_offset = false;      // the device's manual DC offset (Lime)
  bool has_iq_balance = false;     // the device's IQ balance (Lime)
  bool has_gain_mode = false;      // the Pluto's gain mode (AGC) through the module
  bool has_clocking = false;       // the Lime's clocking parameters
  std::vector<std::string> clock_sources;
  std::string clock_source;
  double reference_clock_rate_hz = 0;
  double master_clock_rate_hz = 0; // the device's master clock rate, read-only
  bool has_oversampling = false;   // the Lime's OVERSAMPLING setting
  std::int64_t oversampling = 0;   // its value, 0 = auto
  bool has_gfir = false;           // the Lime's GFIR settings
  bool gfir_on = false;            // the current ENABLE_GFIR_LPF state
  bool has_calibrate_rx = false;   // the device carries the CALIBRATE setting (the Lime)
  // The libiio rows (Pluto over ip:): each present when its attribute reads at open
  bool pluto_dc_offset_mode = false;    // the Pluto's DC offset tracking, through bb_dc_offset_tracking_en
  bool bb_dc_offset_tracking = false;   // its value
  std::optional<bool> iq_tracking;      // the libiio quadrature_tracking_en value; nothing when the attribute is absent
  bool freq_correction_present = false; // the libiio xo_correction exists
  double freq_correction_value = 0;     // its value, in the attribute's own unit
  bool rssi_present = false;            // the libiio rssi of ad9361-phy voltage0 exists
  std::optional<double> rssi;           // its value, none until read
  bool agc_libiio = false;              // the libiio gain_control_mode exists (ip:): all four choices
  std::string agc_mode = "manual";      // the libiio gain_control_mode value, over ip:
  // The autos: on, the derivation picks the rate and the bandwidth; off, the fixed values are the settings
  bool sample_rate_auto = true;
  bool bandwidth_auto = true;
  double fixed_sample_rate = 0; // the fixed rate while the auto is off
  double fixed_bandwidth = 0;   // the fixed bandwidth while the auto is off
  // The libiio context info the module's getHardwareInfo carries
  std::optional<std::string> hw_serial;
  std::optional<std::string> fw_version;
  // The receive settings as last written on each channel, in that order, under the first receiver's ids; the GFIR LPF is
  // one for all of them.
  std::map<std::size_t, device::Values> receive_settings;
  std::optional<bool> wanted_gfir;
  // The sensors and their poll
  std::vector<Sensor> sensors;
  // the last poll's host time; the minimum marks "never polled", so the first acquire's poll is due whatever the clock
  std::chrono::steady_clock::time_point last_sensor_poll = std::chrono::steady_clock::time_point::min();
  device::Clock const *clock = nullptr; // the host clock of the sensor poll

  // The sweep window and the RBW, plugin-side; the LO, the rate and the FFT size derive from them
  double center_hz = default_frequency_hz;
  double span_hz = default_span_hz;
  double rbw_target_hz = default_rbw_hz;      // the requested RBW; the value reads back as the resolved one
  double sweep_time_s = default_sweep_time_s; // the zero-span sweep's length; it shapes the zero-span frame only

  // The display values, plugin-side
  double ref_level = default_ref_level_dbfs;
  double display_range = default_display_range_db;

  // The derived FFT size and the trace window
  std::int64_t fft_size = 0;
  Window window = Window::rectangle;
  bool stepped = false; // the window is wider than one capture and is swept in LO steps
  bool switching_on = false;
  std::size_t stream_buffer = 0; // the buffer length the receive stream was set up with
  std::size_t stale_samples = 0; // to drop before the step's block, of a driver without a stream time

  // The trace settings, plugin-side: the point count, the detector, the trace mode and the average count
  std::int64_t points = default_sweep_points;
  std::string detector = "peak";
  std::string trace_mode = "clear_write";
  std::int64_t average_count = 10;

  // The hold and average state, restarted with the settings sequence or a mode write; one slot per stream channel
  std::uint64_t held_sequence = 0;
  std::array<std::vector<double>, 2> max_hold;
  std::array<std::vector<double>, 2> min_hold;
  std::array<std::deque<std::vector<double>>, 2> power_ring; // the last average_count frames' power per channel, for the average mode

  // The zero-span sweep's accumulated block levels and the gap seen in them; both restart with the settings sequence
  std::array<std::vector<float>, 2> zero_span_levels; // one envelope per stream channel
  bool zero_span_gap = false;

  // The clipping flags: the last read block's, and the ones the zero-span and the stepped sweeps accumulate over their
  // blocks; a frame made from a clipped block carries `overload`.
  bool block_clipped = false;
  bool zero_span_clipped = false;
  bool step_clipped = false;
  // While tracking, the bin group levels of every step of the sweep before: what a step that lost some of the
  // transmitter's signal is seen by.
  std::vector<std::vector<float>> tracked_levels;

  // The stream and its buffers, reused across frames
  void *stream = nullptr;
  bool stream_active = false;
  bool stream_died = false;                      // the last read failed or stalled, and no sample came since
  int dead_runs = 0;                             // the acquire calls that failed since then
  bool mimo = false;                             // the stream runs on both RX channels {0, 1} as one stream
  std::size_t read_block = 0;                    // samples read per read_stream call, == fft_size
  std::vector<std::complex<float>> read_buffer;  // the first stream channel's block
  std::vector<std::complex<float>> read_buffer2; // the second stream channel's block, when the stream runs on both
  std::vector<std::int16_t> cs16_buffer;         // the CS16 read buffer: 2 * read_block interleaved I/Q int16
  std::vector<std::int16_t> cs16_buffer2;        // the second stream channel's, when it runs on both
  std::vector<std::complex<float>> fft_buffer;
  std::vector<float> window_coefficients; // the window's coefficients of the current size, computed once
  double window_gain = 1.0;               // the sum of window_coefficients, the trace's normalisation

  std::uint64_t settings_sequence = 1;
  std::uint64_t stream_sequence = 0; // the settings sequence the current iq run started under
  double iq_time_s = 0;              // x position of the next iq block, in s from the stream start
  bool gap_pending = false;
  double last_trace_s = -trace_min_interval_s; // stream time of the last trace frame
  long long expected_time_ns = 0;              // the stream time the next block should start at
  bool have_stream_time = false;               // the driver reports a stream time
  // The host clock's account of a driver without a stream time (the plutosdr); see count_by_host_clock.
  std::optional<std::chrono::steady_clock::time_point> host_origin;
  double host_stream_s = 0; // stream time delivered since the origin
  double host_least_lag_s = 0;
  long long stale_before_ns = 0; // drop the blocks before this stream time (after a settings write)
  device::Values provenance;     // the shapes_data values of the current settings sequence, built once
  bool provenance_valid = false;

  device::Schema built_schema;
};

} // namespace rfbench::plugins::soapy

#endif
