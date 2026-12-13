// The receive-only SDR plugin of doc/plugins/soapy.md: the SoapySDR calls (through the Soapy interface) wrapped into the
// Device model. It never transmits (§2b): no setup_stream with soapysdr_tx, no write_stream, no TX setting.

#include "soapy_device.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <numeric>
#include <complex>
#include <cstdint>
#include <map>
#include <ranges>
#include <utility>

#include "fft.hpp"
#include "rfbench/device/plugin.hpp"

namespace rfbench::plugins::soapy {
namespace {

using namespace rfbench::device;

// The SoapySDR readStream result codes the plugin interprets (SoapySDR/Errors.h); the interface returns the raw code.
constexpr long soapysdr_timeout = -1;
constexpr long soapysdr_stream_error = -2;
constexpr long soapysdr_corruption = -3;
constexpr long soapysdr_overflow = -4;
constexpr long soapysdr_not_supported = -5;

// The read timeout of one read_stream call, in microseconds: short enough that a close is seen within ~50 ms (§3).
constexpr long read_timeout_us = 50000;

// The native RX full scale of the plutosdr module's CS16 stream (SoapyPlutoSDR getNativeStreamFormat,
// PlutoSDR_Streaming.cpp:26-35); the plugin's CS16 path converts the module's int16 I/Q pairs by this (doc/plugins/soapy.md
// §6d). LimeSDR keeps CF32 (§5), so no other full scale is needed.
constexpr float cs16_full_scale = 2048.0F;

// The slowest trace rate: one trace frame per 1/30 s of stream time, so a fast iq rate does not flood the trace consumers
// (§3). The iq frames stay complete.
constexpr double trace_min_interval_s = 1.0 / 30.0;

// The FFT sizes the trace parameter takes, powers of two; the derived size stays inside them (doc/plugins/soapy.md §3b).
constexpr std::int64_t fft_sizes[] = {256, 512, 1024, 2048, 4096, 8192, 16384};
constexpr int fft_size_min_exp = 8;  // 256
constexpr int fft_size_max_exp = 14; // 16384

// The sweep window and the RBW the open starts at (§2c step 4): the device's frequency as the center, span 2 MHz, RBW
// 10 kHz. The display defaults of §4.
constexpr double default_span_hz = 2e6;
constexpr double default_rbw_hz = 10e3;
constexpr double default_ref_level_dbfs = 0.0;
constexpr double default_display_range_db = 100.0;

// The usable band of one capture: this fraction of the sample rate, below the anti-alias roll-off (§3b step 2).
constexpr double usable_band_fraction = 0.8;
// The LO guard in resolution bins of the requested RBW: at least twice the widest main-lobe half-width of the supported
// windows (Blackman-Harris, 4 bins), with the power-of-two rounding of the FFT size between (§3b step 2).
constexpr int lo_guard_bins = 8;
// The LO guard's fixed part, in Hz, whatever the RBW: the DC spike's skirt of the LimeSDR stays above the noise floor this
// far from the LO (measured 2026-12-12, doc/plugins/soapy.md §3b step 2).
constexpr double lo_guard_hz = 150e3;

// The cap on the points of one trace frame (§3b step 8): an RBW that would give more is coerced up to the smallest that
// fits, so a very wide window at a fine RBW cannot flood a consumer with points.
constexpr std::int64_t max_trace_points = 32768;
// The step rate of the plutosdr driver's wide windows (§3b step 8): its data link sustains 8 MS/s (P5q), and at the
// device's highest rate the driver buffer overflows between steps and corrupts the blocks (measured 2026-12-12), so it
// steps at the sustained rate; every other driver steps at its highest sample rate.
constexpr double plutosdr_step_rate_hz = 8e6;
// The near-LO strip of a stepped sweep (§3b step 8): the LimeSDR's measured noise floor within about 5 MHz of the LO is
// biased by up to ~10 dB against the floor farther away, and it moves with the LO, so a step whose LO sits inside the
// strip prints a floor step at the seam (measured 2026-12-12, doc/plugins/soapy.md §3b step 8). Each step's LO is
// therefore placed at least this far below its sub-window — but never so far that the sub-window would vanish, so a low
// step rate (the plutosdr's 8 MS/s) keeps the ordinary guard.
constexpr double near_lo_strip_hz = 6e6;

// The equivalent noise bandwidth of a window in bins (§3b step 5).
constexpr double enbw_of(Window window) {
  switch (window) {
  case Window::rectangle:
    return 1.0;
  case Window::hann:
    return 1.5;
  case Window::blackman_harris:
    return 2.0;
  }
  return 1.0;
}

// The equality of two values for an applied-or-coerced decision (the FSH's rule, fsh.md §2c).
bool values_equal(double a, double b) {
  return std::abs(a - b) <= 1e-6 + 1e-9 * std::abs(a);
}

// A device name as a parameter or choice id: lower case, characters outside [a-z0-9_] become '_'.
std::string sanitize_id(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (char c : name) {
    out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '_';
  }
  return out;
}

// The sanitized ids of a list of device names, unique: two names that sanitize alike (e.g. "LNA-W" and "LNAP") get "_2",
// "_3" suffixes, so the schema never holds a duplicate id.
std::vector<std::string> unique_ids(std::vector<std::string> const &names) {
  std::vector<std::string> ids;
  ids.reserve(names.size());
  std::map<std::string, int> counts; // base id -> how many names sanitized to it so far
  for (std::string const &name : names) {
    std::string const base = sanitize_id(name);
    int const count = ++counts[base];
    ids.push_back(count == 1 ? base : base + "_" + std::to_string(count));
  }
  return ids;
}

std::optional<double> real_of(Value const &value) {
  if (auto const *d = std::get_if<double>(&value)) {
    return *d;
  }
  if (auto const *i = std::get_if<std::int64_t>(&value)) {
    return static_cast<double>(*i);
  }
  return std::nullopt;
}

bool in_range(double x, double low, double high) {
  return x >= low && x <= high; // false for NaN
}

// The overall bounds of a range list, or nothing when the list is empty (a write is then rejected).
struct Bounds {
  double min = 0;
  double max = 0;
};
std::optional<Bounds> bounds_of(SoapyRangeList const &list) {
  if (list.empty()) {
    return std::nullopt;
  }
  Bounds bounds{list.front().min, list.front().max};
  for (SoapyRange const &r : list) {
    bounds.min = std::min(bounds.min, r.min);
    bounds.max = std::max(bounds.max, r.max);
  }
  return bounds;
}

// A value the device takes: the value when it is positive and inside the range, else the fallback clamped into it.
double fit(double value, SoapyRangeList const &ranges, double fallback) {
  auto const bounds = bounds_of(ranges);
  if (!bounds) {
    return fallback;
  }
  if (value > 0 && in_range(value, bounds->min, bounds->max)) {
    return value;
  }
  return std::clamp(fallback, bounds->min, bounds->max);
}

// Value equality for the read-back comparison; the variant's own == needs one for Table, which the SDK does not declare.
bool value_equals(Value const &a, Value const &b) {
  if (a.index() != b.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &x) -> bool {
        using Alternative = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<Alternative, Table>) {
          Table const &other = std::get<Table>(b);
          return x.columns == other.columns && x.rows == other.rows;
        } else {
          return x == std::get<Alternative>(b);
        }
      },
      a);
}

// The LO, sample rate, bandwidth and FFT size one window and RBW derive (doc/plugins/soapy.md §3b).
struct Derivation {
  bool ok = false;
  std::string rejection;    // why the window entries are rejected, when the derivation cannot place the window
  double center = 0;        // the window the derivation ran on
  double span = 0;
  double lo = 0;            // the LO frequency (§3b step 3); the first step's LO when the window is stepped
  double rate = 0;          // the sample rate (§3b step 4); the step rate when the window is stepped
  double bandwidth = 0;     // the analogue bandwidth that follows the rate (§3b step 4)
  std::int64_t fft_size = 0; // the FFT size the RBW sets (§3b step 5)
  bool stepped = false;     // the window is wider than one capture and is swept in LO steps (§3b step 8)
};

// The FFT bin indices of one crop (§3b step 7): `first` and `last` (inclusive) are the indices whose centres lie inside
// the window edges; a window that holds no bin centre delivers the single index nearest its start.
struct CropIndices {
  std::size_t first = 0;
  std::size_t last = 0;
};

/**
 * Combines the frame's bins into `points` points by the detector (doc/plugins/soapy.md §3). The bins are split into
 * `points` groups as evenly as possible by index; peak takes the group's maximum, neg_peak its minimum, rms the power
 * mean of its bins, and sample the group's middle bin — the bin nearest the point's centre.
 *
 * @param bins the cropped (or stitched) frame's bins, in frequency order
 * @param detector the detector's choice id: peak, neg_peak, sample or rms
 * @param points the output point count, at most bins.size() — a larger request is one bin per point (§3)
 *
 * @return points values in the frame's unit (dBFS)
 */
std::vector<float> detect_points(std::span<float const> bins, std::string const &detector, std::size_t points) {
  std::size_t const n = bins.size();
  if (points == 0 || points >= n) {
    return std::vector<float>(bins.begin(), bins.end()); // one bin per point (§3)
  }
  std::vector<float> out;
  out.reserve(points);
  for (std::size_t i = 0; i < points; ++i) {
    std::size_t const first = i * n / points;
    std::size_t const last = (i + 1) * n / points; // exclusive; the groups tile [0, n) and none is empty
    auto const group = bins.subspan(first, last - first);
    if (detector == "neg_peak") {
      out.push_back(*std::min_element(group.begin(), group.end()));
    } else if (detector == "sample") {
      out.push_back(group[(last - first) / 2]);
    } else if (detector == "rms") {
      double power = 0;
      for (float const bin : group) {
        power += std::pow(10.0, static_cast<double>(bin) / 10.0);
      }
      out.push_back(static_cast<float>(10.0 * std::log10(power / static_cast<double>(group.size()))));
    } else { // peak — the default
      out.push_back(*std::max_element(group.begin(), group.end()));
    }
  }
  return out;
}

// The device: one SoapySDR RX stream delivered as an iq and a trace stream (§3). Every method runs on the runner's one
// thread; no locks inside (§4.1).
class SoapyDevice final : public Device {
public:
  SoapyDevice(std::unique_ptr<Soapy> sdr, std::string stream_format)
      : sdr_(std::move(sdr)), stream_format_(std::move(stream_format)), cs16_(stream_format_ == "CS16") {}
  ~SoapyDevice() override;
  SoapyDevice(SoapyDevice const &) = delete;
  SoapyDevice &operator=(SoapyDevice const &) = delete;

  Result<void> initialize(Progress &progress);

  Schema schema() override { return schema_; }
  Result<Values> read(std::span<const Id> ids, Progress &progress) override;
  Result<WriteReport> write(Values const &changes, Progress &progress) override;
  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override;
  Result<void> acquire(Sink &sink) override;

private:
  [[nodiscard]] Derivation derive_window(double center, double span, double rbw) const;
  bool apply_derivation(Derivation const &d, std::string &error_message);
  Result<void> apply_stream_settings();
  void read_ranges();
  void read_settings();
  Result<void> switch_channel(std::size_t new_channel);
  void build_schema();
  Value value_of(Id const &id) const;
  Values provenance_now();
  Result<void> setup_and_activate(bool activate);
  Result<void> teardown_stream();
  void prepare_trace();
  CropIndices crop_indices(double lo, double edge_start, double edge_stop) const;
  std::size_t frame_bin_count() const;
  void clear_trace_hold();
  void apply_trace_mode(std::vector<float> &values);
  Frame make_iq_frame(std::size_t count, bool gap);
  Frame make_trace_frame(std::size_t count, bool gap);
  Result<void> acquire_stepped(Sink &sink);
  Frame make_stepped_trace_frame(double start, double stop, std::vector<float> bins);

  std::unique_ptr<Soapy> sdr_;

  // The RX wire format this device sets up (§6d); the CS16 path converts the module's int16 blocks by cs16_full_scale.
  std::string stream_format_;
  bool cs16_ = false;

  // identity and ranges, read at open (§2c)
  std::string driver_key_;
  std::string hardware_key_;
  std::string serial_;
  std::string name_;
  std::size_t num_channels_ = 1;
  SoapyRangeList frequency_range_;
  SoapyRangeList sample_rate_range_;
  SoapyRangeList bandwidth_range_;
  SoapyRange gain_range_;
  std::vector<std::string> gain_elements_; // the device's element names, in order
  std::vector<std::string> gain_ids_;      // their sanitized ids, parallel to gain_elements_
  std::vector<SoapyRange> gain_element_ranges_; // parallel to gain_elements_
  std::map<std::string, std::string> gain_id_to_name_; // sanitized "gain.<x>" id -> device name
  std::vector<std::string> antennas_;      // the device's antenna names
  std::vector<std::string> antenna_ids_;   // their sanitized ids, parallel to antennas_
  std::map<std::string, std::string> antenna_id_to_name_; // sanitized id -> device name
  std::map<std::string, std::string> antenna_name_to_id_; // device name -> sanitized id (unique_ids keeps collisions apart)

  // the settings, read back from the device
  std::size_t channel_ = 0;
  double frequency_ = 0;
  double sample_rate_ = 0;
  double bandwidth_ = 0;
  double gain_ = 0;
  std::map<std::string, double> element_gains_; // by device element name
  std::string antenna_;

  // the sweep window and the RBW, plugin-side; the LO, the rate and the FFT size derive from them (§3b)
  double center_hz_ = 100e6;
  double span_hz_ = default_span_hz;
  double rbw_target_hz_ = default_rbw_hz; // the requested RBW; the value reads back as the resolved one (§3b step 5)

  // the display values, plugin-side (§4)
  double ref_level_ = default_ref_level_dbfs;
  double display_range_ = default_display_range_db;

  // the derived FFT size and the trace window (§4)
  std::int64_t fft_size_ = 0;
  Window window_ = Window::rectangle;
  bool stepped_ = false; // the window is wider than one capture and is swept in LO steps (§3b step 8)

  // the trace settings, plugin-side (§3): the point count, the detector, the trace mode and the average count
  std::int64_t points_ = 1001;
  std::string detector_ = "peak";
  std::string trace_mode_ = "clear_write";
  std::int64_t average_count_ = 10;

  // the hold and average state, restarted with the settings sequence or a mode write (§3)
  std::uint64_t held_sequence_ = 0;
  std::vector<double> max_hold_;
  std::vector<double> min_hold_;
  std::deque<std::vector<double>> power_ring_; // the last average_count_ frames' power, for the average mode

  // the stream and its buffers, reused across frames (§3)
  void *stream_ = nullptr;
  bool stream_active_ = false;
  std::size_t read_block_ = 0; // samples read per read_stream call, == fft_size_
  std::vector<std::complex<float>> read_buffer_;
  std::vector<std::int16_t> cs16_buffer_; // the CS16 read buffer: 2 * read_block_ interleaved I/Q int16 (§6d)
  std::vector<std::complex<float>> fft_buffer_;
  std::vector<float> window_table_; // the window's coefficients of the current size, computed once (§3)
  double window_gain_ = 1.0;        // the sum of window_table_, the trace's normalisation

  std::uint64_t settings_sequence_ = 1;
  std::uint64_t stream_sequence_ = 0; // the settings sequence the current iq run started under
  double iq_time_s_ = 0; // x position of the next iq block, in s from the stream start
  bool gap_pending_ = false;
  double last_trace_s_ = -trace_min_interval_s; // stream time of the last trace frame (§3)
  long long expected_time_ns_ = 0;              // the stream time the next block should start at
  bool have_stream_time_ = false;               // the driver reports a stream time
  long long stale_before_ns_ = 0;               // drop the blocks before this stream time (after a settings write, §3)
  Values provenance_;                           // the shapes_data values of the current settings sequence, built once (§3)
  bool provenance_valid_ = false;

  Schema schema_;
};

SoapyDevice::~SoapyDevice() {
  // No blocking wait: deactivate and close the stream and let the Soapy interface release the device (§2c).
  if (stream_ != nullptr) {
    (void)sdr_->deactivate_stream(stream_);
    sdr_->close_stream(stream_);
    stream_ = nullptr;
    stream_active_ = false;
  }
}

// §2c: identity, ranges, lists, the stream, the read-back.
Result<void> SoapyDevice::initialize(Progress &progress) {
  if (progress.stop_requested() != StopReason::none) {
    return std::unexpected{Error{Code::cancelled, "soapy: the open was cancelled", {}}};
  }
  driver_key_ = sdr_->driver_key();
  hardware_key_ = sdr_->hardware_key();
  auto const info = sdr_->hardware_info();
  auto const info_serial = info.find("serial");
  serial_ = info_serial != info.end() ? info_serial->second : std::string{};
  auto const info_name = info.find("name");
  name_ = info_name != info.end() ? info_name->second : hardware_key_;

  num_channels_ = sdr_->num_channels(soapysdr_rx);
  if (num_channels_ == 0) {
    return std::unexpected{Error{Code::device_error, "the SDR reports no RX channel", {}}};
  }
  read_ranges();

  // The open writes nothing (device model §4): it reads the LO the device holds and places the default window so
  // that the derivation's LO is exactly it (§3b step 3: lo = start − guard), so no setFrequency goes out and the LO
  // stays where the device holds it across open and close.
  frequency_ = fit(sdr_->get_frequency(soapysdr_rx, channel_), frequency_range_, 100e6);
  double const open_guard = lo_guard_hz + lo_guard_bins * default_rbw_hz / enbw_of(Window::rectangle);
  center_hz_ = frequency_ + open_guard + default_span_hz / 2;
  span_hz_ = default_span_hz;
  rbw_target_hz_ = default_rbw_hz;
  Derivation const derived = derive_window(center_hz_, span_hz_, rbw_target_hz_);
  if (!derived.ok) {
    return std::unexpected{Error{Code::device_error, "soapy: " + derived.rejection, {}}};
  }
  center_hz_ = derived.center;
  span_hz_ = derived.span;
  fft_size_ = derived.fft_size;
  stepped_ = derived.stepped;
  read_block_ = static_cast<std::size_t>(fft_size_);
  prepare_trace();

  if (progress.stop_requested() != StopReason::none) { // a stop is seen between the open's steps (§2c)
    return std::unexpected{Error{Code::cancelled, "soapy: the open was cancelled", {}}};
  }

  // Read every setting back (§4); the settings sequence starts at 1.
  read_settings();
  build_schema();
  stream_sequence_ = settings_sequence_;
  return {};
}

// Reads every setting of the current channel back from the device (§4).
void SoapyDevice::read_settings() {
  frequency_ = sdr_->get_frequency(soapysdr_rx, channel_);
  sample_rate_ = sdr_->get_sample_rate(soapysdr_rx, channel_);
  bandwidth_ = sdr_->get_bandwidth(soapysdr_rx, channel_);
  gain_ = sdr_->get_gain(soapysdr_rx, channel_);
  element_gains_.clear();
  for (std::string const &element : gain_elements_) {
    element_gains_[element] = sdr_->get_gain(soapysdr_rx, channel_, element);
  }
  antenna_ = sdr_->get_antenna(soapysdr_rx, channel_);
  provenance_valid_ = false;
}

// The derivation of doc/plugins/soapy.md §3b: the window, the LO outside it, the sample rate that holds the window in the
// usable band (or the step rate when it is wider than one capture), the bandwidth that follows the rate and the FFT size
// the RBW sets within the point cap.
Derivation SoapyDevice::derive_window(double center, double span, double rbw) const {
  Derivation d;
  double const enbw = enbw_of(window_);
  double const guard = lo_guard_hz + lo_guard_bins * rbw / enbw;
  d.center = center;
  d.span = span;
  auto const rate_bounds = bounds_of(sample_rate_range_);
  // A window wider than one capture at the device's highest rate is swept in LO steps (§3b step 8). It steps at the
  // device's highest rate, except the plutosdr (driver key "PlutoSDR"), whose 8 MS/s link cannot drain a 61.44 MS/s
  // capture (measured 2026-12-12).
  if (rate_bounds && span > std::max(0.0, rate_bounds->max * usable_band_fraction / 2 - guard)) {
    d.stepped = true;
    d.rate = rate_bounds->max;
    if (driver_key_ == "PlutoSDR") {
      d.rate = std::min(d.rate, plutosdr_step_rate_hz);
    }
  } else {
    // The smallest achievable rate at or above f_min, so a rate inside a range gap moves to the next range above it (§3b step 4).
    double const f_min = 2 * (d.span + guard) / usable_band_fraction;
    if (rate_bounds) {
      double const f_target = std::min(f_min, rate_bounds->max);
      for (SoapyRange const &r : sample_rate_range_) {
        if (r.max >= f_target) {
          double const candidate = std::max(r.min, f_target);
          if (d.rate == 0 || candidate < d.rate) {
            d.rate = candidate;
          }
        }
      }
      if (d.rate == 0) { // a guard against a device that reports no usable range
        d.rejection = "the window needs a sample rate above the device's range";
        return d;
      }
    } else {
      d.rate = f_min;
    }
  }
  // The bandwidth follows the rate: the smallest achievable value at or above it, else the device's highest (§3b step 4).
  auto const bw_bounds = bounds_of(bandwidth_range_);
  if (bw_bounds) {
    bool found = false;
    for (SoapyRange const &r : bandwidth_range_) {
      if (r.max >= d.rate) {
        double const candidate = std::max(r.min, d.rate);
        if (!found || candidate < d.bandwidth) {
          d.bandwidth = candidate;
          found = true;
        }
      }
    }
    if (!found) {
      d.bandwidth = bw_bounds->max;
    }
  } else {
    d.bandwidth = d.rate;
  }
  // The LO sits outside the window, at start − lo_dist or stop + lo_dist, inside the device's frequency range (§3b step 3);
  // for a stepped window lo_dist is the 6 MHz near-LO strip (§3b step 8), so d.lo is the first step's LO, the one
  // rf.frequency reads back.
  double const start = d.center - d.span / 2;
  double const stop = d.center + d.span / 2;
  // The same lo_dist acquire_stepped places each step's LO at: the near-LO strip when the step rate holds it, else the guard.
  double const lo_dist =
      d.stepped && d.rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  auto const freq_bounds = bounds_of(frequency_range_);
  if (freq_bounds) {
    if (start - lo_dist >= freq_bounds->min) {
      d.lo = start - lo_dist;
    } else if (stop + lo_dist <= freq_bounds->max) {
      d.lo = stop + lo_dist;
    } else {
      d.rejection = "the SDR cannot place its LO around the window";
      return d;
    }
  } else {
    d.lo = start - lo_dist;
  }
  // The FFT size: the power of two closest to ENBW · rate / rbw on a log scale, within the limits (§3b step 5).
  int const exponent = std::clamp(static_cast<int>(std::lround(std::log2(enbw * d.rate / rbw))), fft_size_min_exp,
                                  fft_size_max_exp);
  d.fft_size = 1LL << exponent;
  // The point cap (§3b step 8): an RBW that would give more than max_trace_points points is coerced up, which lowers the
  // FFT size to the largest power of two whose span · fft_size / rate still fits.
  if (d.span > 0 && d.rate > 0) {
    double const max_fft = static_cast<double>(max_trace_points) * d.rate / d.span;
    if (max_fft < static_cast<double>(d.fft_size)) {
      int const capped = std::clamp(static_cast<int>(std::floor(std::log2(max_fft))), fft_size_min_exp, fft_size_max_exp);
      d.fft_size = 1LL << capped;
    }
  }
  d.ok = true;
  return d;
}

// Writes the derivation's LO, sample rate and bandwidth to the device and reads them back (§3b step 6); the FFT size and
// the buffers are committed by the caller. False with the device's message when a Set fails.
bool SoapyDevice::apply_derivation(Derivation const &d, std::string &error_message) {
  if (auto const r = sdr_->set_frequency(soapysdr_rx, channel_, d.lo); !r) {
    error_message = r.error().message;
    return false;
  }
  if (auto const r = sdr_->set_sample_rate(soapysdr_rx, channel_, d.rate); !r) {
    error_message = r.error().message;
    return false;
  }
  if (!bandwidth_range_.empty()) {
    if (auto const r = sdr_->set_bandwidth(soapysdr_rx, channel_, d.bandwidth); !r) {
      error_message = r.error().message;
      return false;
    }
  }
  frequency_ = sdr_->get_frequency(soapysdr_rx, channel_);
  sample_rate_ = sdr_->get_sample_rate(soapysdr_rx, channel_);
  bandwidth_ = sdr_->get_bandwidth(soapysdr_rx, channel_);
  return true;
}

// The rate and the bandwidth the current window derives, written before the stream runs (§2c): the acquisition is
// their moment — SoapyLMS7 needs the sample rate configured before activateStream — and the open writes neither.
// The LO is not written: the window was placed around the LO the device holds (§2c).
Result<void> SoapyDevice::apply_stream_settings() {
  Derivation const derived = derive_window(center_hz_, span_hz_, rbw_target_hz_);
  if (!derived.ok) {
    return std::unexpected{Error{Code::device_error, "soapy: " + derived.rejection, {}}};
  }
  if (auto const r = sdr_->set_sample_rate(soapysdr_rx, channel_, derived.rate); !r) {
    return std::unexpected(r.error());
  }
  if (!bandwidth_range_.empty()) {
    if (auto const r = sdr_->set_bandwidth(soapysdr_rx, channel_, derived.bandwidth); !r) {
      return std::unexpected(r.error());
    }
  }
  sample_rate_ = sdr_->get_sample_rate(soapysdr_rx, channel_);
  bandwidth_ = sdr_->get_bandwidth(soapysdr_rx, channel_);
  return {};
}

// Reads the ranges and the gain and antenna lists of the current channel and maps the schema ids back (§2c, §4).
void SoapyDevice::read_ranges() {
  frequency_range_ = sdr_->frequency_range(soapysdr_rx, channel_);
  sample_rate_range_ = sdr_->sample_rate_range(soapysdr_rx, channel_);
  bandwidth_range_ = sdr_->bandwidth_range(soapysdr_rx, channel_);
  gain_range_ = sdr_->gain_range(soapysdr_rx, channel_);
  gain_elements_ = sdr_->list_gains(soapysdr_rx, channel_);
  gain_ids_ = unique_ids(gain_elements_);
  gain_element_ranges_.assign(gain_elements_.size(), SoapyRange{});
  gain_id_to_name_.clear();
  for (std::size_t i = 0; i < gain_elements_.size(); ++i) {
    gain_element_ranges_[i] = sdr_->gain_range(soapysdr_rx, channel_, gain_elements_[i]);
    gain_id_to_name_["gain." + gain_ids_[i]] = gain_elements_[i];
  }
  antennas_ = sdr_->list_antennas(soapysdr_rx, channel_);
  antenna_ids_ = unique_ids(antennas_);
  antenna_id_to_name_.clear();
  antenna_name_to_id_.clear();
  for (std::size_t i = 0; i < antennas_.size(); ++i) {
    antenna_id_to_name_[antenna_ids_[i]] = antennas_[i];
    antenna_name_to_id_[antennas_[i]] = antenna_ids_[i];
  }
}

// Rebuilds the stream on another channel and re-reads what that channel reports (§4): the ranges, the gain elements, the
// antennas and the settings, so the schema describes the new channel. An idle device stays idle across it.
Result<void> SoapyDevice::switch_channel(std::size_t new_channel) {
  bool const was_active = stream_active_;
  if (auto const torn = teardown_stream(); !torn) {
    return std::unexpected(torn.error());
  }
  channel_ = new_channel;
  if (auto const opened = setup_and_activate(was_active); !opened) {
    return std::unexpected(opened.error());
  }
  stream_sequence_ = 0; // the iq run restarts on the new channel
  read_ranges();
  read_settings();
  // The window the plugin holds is placed on the new channel too (§4): the derivation runs again on the new ranges.
  Derivation const derived = derive_window(center_hz_, span_hz_, rbw_target_hz_);
  if (!derived.ok) {
    return std::unexpected{Error{Code::device_error, "soapy: " + derived.rejection, {}}};
  }
  std::string error_message;
  if (!apply_derivation(derived, error_message)) {
    return std::unexpected{Error{Code::device_error, "soapy: " + error_message, {}}};
  }
  center_hz_ = derived.center;
  span_hz_ = derived.span;
  fft_size_ = derived.fft_size;
  stepped_ = derived.stepped;
  read_block_ = static_cast<std::size_t>(fft_size_);
  prepare_trace();
  build_schema();
  stale_before_ns_ = 0; // the new stream has its own clock
  return {};
}

// Sets up the RX stream on the current channel and activates it when asked (§2c step 5); a rebuild while idle does not
// activate, so an idle device stays idle (§3).
Result<void> SoapyDevice::setup_and_activate(bool activate) {
  auto const stream = sdr_->setup_stream(soapysdr_rx, stream_format_, std::vector<std::size_t>{channel_}, {{"skipCal", "true"}});
  if (!stream) {
    return std::unexpected(stream.error());
  }
  stream_ = *stream;
  if (!activate) {
    return {};
  }
  auto const activated = sdr_->activate_stream(stream_);
  if (!activated) {
    sdr_->close_stream(stream_);
    stream_ = nullptr;
    return std::unexpected(activated.error());
  }
  stream_active_ = true;
  return {};
}

Result<void> SoapyDevice::teardown_stream() {
  if (stream_ == nullptr) {
    return {};
  }
  if (stream_active_) {
    if (auto const deactivated = sdr_->deactivate_stream(stream_); !deactivated) {
      return std::unexpected(deactivated.error());
    }
    stream_active_ = false;
  }
  sdr_->close_stream(stream_);
  stream_ = nullptr;
  return {};
}

// Re-sizes the read and FFT buffers and recomputes the window table and its coherent gain: only when the FFT size or the
// window changes, never per block (§3).
void SoapyDevice::prepare_trace() {
  read_buffer_.assign(read_block_, std::complex<float>{});
  if (cs16_) {
    cs16_buffer_.assign(2 * read_block_, 0); // the module's CS16 read fills interleaved I/Q int16 pairs (§6d)
  }
  fft_buffer_.assign(static_cast<std::size_t>(fft_size_), std::complex<float>{});
  window_table_ = window_table(window_, static_cast<std::size_t>(fft_size_));
  window_gain_ = std::accumulate(window_table_.begin(), window_table_.end(), 0.0);
}

// The FFT bin indices of one crop (§3b step 7): the indices whose centres lie inside [edge_start, edge_stop] for one LO,
// or the single index nearest the start when the window holds no bin centre. The caller guarantees a positive rate and
// FFT size.
CropIndices SoapyDevice::crop_indices(double lo, double edge_start, double edge_stop) const {
  double const bin_hz = sample_rate_ / static_cast<double>(fft_size_);
  double const bin0 = lo - sample_rate_ / 2; // the frequency of index 0 after the fft-shift
  double const last_index = static_cast<double>(fft_size_) - 1;
  double const k_first = std::ceil((edge_start - bin0) / bin_hz);
  double const k_last = std::floor((edge_stop - bin0) / bin_hz);
  if (k_last >= k_first) {
    return {static_cast<std::size_t>(std::clamp(k_first, 0.0, last_index)),
            static_cast<std::size_t>(std::clamp(k_last, 0.0, last_index))};
  }
  double const nearest = static_cast<double>(std::lround((edge_start - bin0) / bin_hz));
  auto const index = static_cast<std::size_t>(std::clamp(nearest, 0.0, last_index));
  return {index, index};
}

// The number of bins the current window's trace frame carries before the detector (§3): the crop of §3b step 7 for one
// capture, the sum of the per-step crops of a stepped sweep (§3b step 8).
std::size_t SoapyDevice::frame_bin_count() const {
  if (sample_rate_ <= 0 || fft_size_ <= 0) {
    return 0;
  }
  double const start = center_hz_ - span_hz_ / 2;
  double const stop = center_hz_ + span_hz_ / 2;
  if (!stepped_) {
    CropIndices const crop = crop_indices(frequency_, start, stop);
    return crop.last - crop.first + 1;
  }
  // The stepped sweep's LO placement — the same arithmetic acquire_stepped uses (§3b step 8).
  double const enbw = enbw_of(window_);
  double const guard = lo_guard_hz + lo_guard_bins * rbw_target_hz_ / enbw;
  double const lo_dist =
      sample_rate_ * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  double const sub_width = sample_rate_ * usable_band_fraction / 2 - lo_dist;
  std::size_t const n_steps =
      sub_width > 0 && span_hz_ > 0 ? static_cast<std::size_t>(std::ceil(span_hz_ / sub_width)) : 1;
  auto const freq_bounds = bounds_of(frequency_range_);
  std::size_t total = 0;
  for (std::size_t step = 0; step < n_steps; ++step) {
    double const sub_start = start + span_hz_ * static_cast<double>(step) / static_cast<double>(n_steps);
    double const sub_stop = start + span_hz_ * static_cast<double>(step + 1) / static_cast<double>(n_steps);
    double const lo =
        freq_bounds.has_value() && sub_start - lo_dist >= freq_bounds->min ? sub_start - lo_dist : sub_stop + lo_dist;
    CropIndices const crop = crop_indices(lo, sub_start, sub_stop);
    total += crop.last - crop.first + 1;
  }
  return total;
}

// Clears the held and averaged state (§3).
void SoapyDevice::clear_trace_hold() {
  max_hold_.clear();
  min_hold_.clear();
  power_ring_.clear();
}

// Runs the trace mode over one frame's detected points (§3): max/min hold keep the running per-point extreme, the
// average mode delivers the mean of the power of the last average_count_ frames. Hold and average restart with the
// settings sequence.
void SoapyDevice::apply_trace_mode(std::vector<float> &values) {
  if (held_sequence_ != settings_sequence_) {
    held_sequence_ = settings_sequence_;
    clear_trace_hold();
  }
  if (values.empty()) {
    return;
  }
  if (trace_mode_ == "max_hold" || trace_mode_ == "min_hold") {
    std::vector<double> &held = trace_mode_ == "max_hold" ? max_hold_ : min_hold_;
    if (held.size() != values.size()) {
      held.assign(values.begin(), values.end()); // a point-count change restarts the hold
    } else {
      for (std::size_t i = 0; i < values.size(); ++i) {
        held[i] = trace_mode_ == "max_hold" ? std::max(held[i], static_cast<double>(values[i]))
                                            : std::min(held[i], static_cast<double>(values[i]));
      }
    }
    for (std::size_t i = 0; i < values.size(); ++i) {
      values[i] = static_cast<float>(held[i]);
    }
  } else if (trace_mode_ == "average") {
    if (!power_ring_.empty() && power_ring_.front().size() != values.size()) {
      power_ring_.clear(); // a point-count change restarts the average
    }
    std::vector<double> power(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
      power[i] = std::pow(10.0, static_cast<double>(values[i]) / 10.0);
    }
    power_ring_.push_back(std::move(power));
    if (power_ring_.size() > static_cast<std::size_t>(average_count_)) {
      power_ring_.pop_front();
    }
    std::vector<double> mean(values.size(), 0.0);
    for (std::vector<double> const &frame_power : power_ring_) {
      for (std::size_t i = 0; i < values.size(); ++i) {
        mean[i] += frame_power[i];
      }
    }
    double const n = static_cast<double>(power_ring_.size());
    for (std::size_t i = 0; i < values.size(); ++i) {
      values[i] = static_cast<float>(10.0 * std::log10(mean[i] / n));
    }
  }
  // clear_write: the frame passes through.
}

// ---- schema (§4) ----

void SoapyDevice::build_schema() {
  Schema schema;
  schema.device_label = name_.empty() ? hardware_key_ : name_ + (serial_.empty() ? "" : " " + serial_);
  auto &list = schema.parameters;
  auto make = [](Id id, std::string label, std::string description, Type type, std::string unit, bool shapes, std::string tag) {
    Parameter p;
    p.id = std::move(id);
    p.label = std::move(label);
    p.description = std::move(description);
    p.type = type;
    p.unit = std::move(unit);
    p.shapes_data = shapes;
    p.tag = std::move(tag);
    return p;
  };

  // The sweep window and the RBW are the settings (§3b); the labels and tags are the analyzers' (soapy.md §4).
  {
    auto p = make("sweep.start", "Start", "the low edge of the sweep window.", Type::real, "Hz", true, "spectrum.start");
    for (SoapyRange const &r : frequency_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    list.push_back(std::move(p));
  }
  {
    auto p = make("sweep.stop", "Stop", "the high edge of the sweep window.", Type::real, "Hz", true, "spectrum.stop");
    for (SoapyRange const &r : frequency_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    list.push_back(std::move(p));
  }
  {
    auto p = make("sweep.center", "Center", "the middle of the window; the span stays.", Type::real, "Hz", true, "spectrum.center");
    for (SoapyRange const &r : frequency_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    list.push_back(std::move(p));
  }
  {
    auto p = make("sweep.span", "Span", "the width of the window; the center stays; 0 is zero span.", Type::real, "Hz", true, "spectrum.span");
    list.push_back(std::move(p));
  }
  {
    auto p = make("sweep.points", "Points", "the points per trace; the window's bins combine into them by the detector.",
                  Type::integer, "", true, "spectrum.points");
    p.ranges = {Range{101, static_cast<double>(max_trace_points), 1}};
    list.push_back(std::move(p));
  }
  {
    auto p = make("rbw", "RBW", "the resolution bandwidth; the plugin resolves it to the FFT size.", Type::real, "Hz", true, "spectrum.rbw");
    list.push_back(std::move(p));
  }
  {
    auto p = make("detector", "Detector", "how the FFT bins of one output point combine.", Type::choice, "", true,
                  "spectrum.detector");
    p.choices = {Choice{"peak", "Positive peak", "peak"}, Choice{"neg_peak", "Negative peak", "neg_peak"},
                 Choice{"sample", "Sample", "sample"}, Choice{"rms", "RMS", "rms"}};
    list.push_back(std::move(p));
  }
  {
    auto p = make("trace[1].mode", "Trace mode", "what the trace does over the frames.", Type::choice, "", true,
                  "spectrum.trace_mode");
    p.choices = {Choice{"clear_write", "Clear/write", "clear_write"}, Choice{"max_hold", "Max hold", "max_hold"},
                 Choice{"min_hold", "Min hold", "min_hold"}, Choice{"average", "Average", "average"}};
    list.push_back(std::move(p));
  }
  {
    auto p = make("trace[1].average_count", "Sweep count", "the frames the average mode averages.", Type::integer, "",
                  true, "spectrum.average_count");
    p.ranges = {Range{1, 1000, 1}};
    list.push_back(std::move(p));
  }
  {
    auto p = make("ref_level", "Reference level", "the top of the display's level axis.", Type::real, "dBFS", false, "spectrum.ref_level");
    list.push_back(std::move(p));
  }
  {
    auto p = make("display.range", "Display range", "the level span from the reference level down.", Type::real, "dB", false, "spectrum.display_range");
    list.push_back(std::move(p));
  }
  {
    auto p = make("rf.frequency", "Center frequency", "the centre of the received band: the derived LO (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &r : frequency_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    p.access = Access::read; // a result of the window (§3b), not a setting
    list.push_back(std::move(p));
  }
  {
    auto p = make("rf.sample_rate", "Sample rate", "samples per second of the received stream, derived from the window (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &r : sample_rate_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    p.access = Access::read;
    list.push_back(std::move(p));
  }
  {
    auto p = make("rf.bandwidth", "Bandwidth", "the analogue bandwidth of the receive filter; it follows the rate (§3b).", Type::real, "Hz", true, "");
    for (SoapyRange const &r : bandwidth_range_) {
      p.ranges.push_back(Range{r.min, r.max, r.step});
    }
    p.access = Access::read;
    list.push_back(std::move(p));
  }
  {
    auto p = make("gain", "Gain", "the overall receive gain, distributed across the elements.", Type::real, "dB", true, "");
    p.ranges = {Range{gain_range_.min, gain_range_.max, gain_range_.step}};
    list.push_back(std::move(p));
  }
  for (std::size_t i = 0; i < gain_elements_.size(); ++i) {
    auto p = make("gain." + gain_ids_[i], gain_elements_[i] + " gain", "the gain of the " + gain_elements_[i] + " element.",
                  Type::real, "dB", true, "");
    p.ranges = {Range{gain_element_ranges_[i].min, gain_element_ranges_[i].max, gain_element_ranges_[i].step}};
    list.push_back(std::move(p));
  }
  {
    auto p = make("antenna", "Antenna", "the receive antenna port.", Type::choice, "", true, "");
    for (std::size_t i = 0; i < antennas_.size(); ++i) {
      p.choices.push_back(Choice{antenna_ids_[i], antennas_[i], ""});
    }
    list.push_back(std::move(p));
  }
  {
    auto p = make("channel", "Channel", "the RX channel the stream is received on.", Type::integer, "", true, "");
    p.ranges = {Range{0, static_cast<double>(num_channels_ - 1), 1}};
    list.push_back(std::move(p));
  }
  {
    // Untagged: §5's spectrum.points is the points per trace, and the frame is cropped to the window (§3b step 7),
    // so its points are not this size.
    auto p = make("trace.fft_size", "FFT size", "the size of the trace FFT, a power of two the RBW sets (§3b).", Type::integer, "", true, "");
    for (std::int64_t size : fft_sizes) {
      p.allowed.push_back(static_cast<double>(size));
    }
    p.access = Access::read;
    list.push_back(std::move(p));
  }
  {
    auto p = make("trace.window", "Window", "the FFT window of the trace.", Type::choice, "", true, "");
    p.choices = {Choice{"rectangle", "Rectangle", ""}, Choice{"hann", "Hann", ""}, Choice{"blackman_harris", "Blackman-Harris", ""}};
    list.push_back(std::move(p));
  }
  for (auto const &[id, label] : {std::pair{"info.driver", "Driver"}, std::pair{"info.hardware", "Hardware"},
                                  std::pair{"info.serial", "Serial"}, std::pair{"info.name", "Name"}}) {
    auto p = make(id, label, "the " + std::string{label} + " the device reports at open.", Type::text, "", false, "");
    p.access = Access::read; // the info values are read at open and never written (§4)
    list.push_back(std::move(p));
  }

  Stream iq;
  iq.id = "iq";
  iq.label = "IQ";
  iq.kind = StreamKind::iq;
  iq.channels = {Id{"rx[1]"}};
  schema.streams.push_back(std::move(iq));
  Stream trace;
  trace.id = "trace";
  trace.label = "Spectrum";
  trace.kind = StreamKind::trace;
  trace.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(trace));

  schema_ = std::move(schema);
}

Value SoapyDevice::value_of(Id const &id) const {
  if (id == "sweep.start") {
    return Value{center_hz_ - span_hz_ / 2};
  }
  if (id == "sweep.stop") {
    return Value{center_hz_ + span_hz_ / 2};
  }
  if (id == "sweep.center") {
    return Value{center_hz_};
  }
  if (id == "sweep.span") {
    return Value{span_hz_};
  }
  if (id == "rbw") {
    // the resolved RBW: ENBW × rate / FFT size, always the number (§3b step 5)
    return Value{sample_rate_ > 0 && fft_size_ > 0 ? enbw_of(window_) * sample_rate_ / static_cast<double>(fft_size_) : 0.0};
  }
  if (id == "ref_level") {
    return Value{ref_level_};
  }
  if (id == "display.range") {
    return Value{display_range_};
  }
  if (id == "sweep.points") {
    // the frame's point count: the request capped by the window's bin count (§3)
    return Value{static_cast<std::int64_t>(
        std::min<std::int64_t>(points_, static_cast<std::int64_t>(frame_bin_count())))};
  }
  if (id == "detector") {
    return Value{detector_};
  }
  if (id == "trace[1].mode") {
    return Value{trace_mode_};
  }
  if (id == "trace[1].average_count") {
    return Value{average_count_};
  }
  if (id == "rf.frequency") {
    return Value{frequency_};
  }
  if (id == "rf.sample_rate") {
    return Value{sample_rate_};
  }
  if (id == "rf.bandwidth") {
    return Value{bandwidth_};
  }
  if (id == "gain") {
    return Value{gain_};
  }
  if (id.starts_with("gain.")) {
    auto const found = gain_id_to_name_.find(id);
    if (found != gain_id_to_name_.end()) {
      auto const gain = element_gains_.find(found->second);
      if (gain != element_gains_.end()) {
        return Value{gain->second};
      }
    }
    return Value{};
  }
  if (id == "antenna") {
    auto const found = antenna_name_to_id_.find(antenna_);
    return found == antenna_name_to_id_.end() ? Value{} : Value{found->second};
  }
  if (id == "channel") {
    return Value{static_cast<std::int64_t>(channel_)};
  }
  if (id == "trace.fft_size") {
    return Value{fft_size_};
  }
  if (id == "trace.window") {
    switch (window_) {
    case Window::rectangle:
      return Value{std::string{"rectangle"}};
    case Window::hann:
      return Value{std::string{"hann"}};
    case Window::blackman_harris:
      return Value{std::string{"blackman_harris"}};
    }
    return Value{};
  }
  if (id == "info.driver") {
    return Value{driver_key_};
  }
  if (id == "info.hardware") {
    return Value{hardware_key_};
  }
  if (id == "info.serial") {
    return Value{serial_};
  }
  if (id == "info.name") {
    return Value{name_};
  }
  return Value{};
}

// The shapes_data values of the current settings sequence, built once and reused by every frame of the run (§3).
Values SoapyDevice::provenance_now() {
  if (provenance_valid_) {
    return provenance_;
  }
  Values out;
  for (Parameter const &p : schema_.parameters) {
    if (p.shapes_data) {
      out.emplace_back(p.id, value_of(p.id));
    }
  }
  provenance_ = out;
  provenance_valid_ = true;
  return provenance_;
}

// ---- read (§4.2) ----

Result<Values> SoapyDevice::read(std::span<const Id> ids, Progress &) {
  // Read from the device what it reports; fft_size, window and channel are plugin copies.
  frequency_ = sdr_->get_frequency(soapysdr_rx, channel_);
  sample_rate_ = sdr_->get_sample_rate(soapysdr_rx, channel_);
  bandwidth_ = sdr_->get_bandwidth(soapysdr_rx, channel_);
  gain_ = sdr_->get_gain(soapysdr_rx, channel_);
  for (std::string const &element : gain_elements_) {
    element_gains_[element] = sdr_->get_gain(soapysdr_rx, channel_, element);
  }
  antenna_ = sdr_->get_antenna(soapysdr_rx, channel_);
  provenance_valid_ = false; // the frames must carry what the read just reported (§3)

  Values out;
  if (ids.empty()) {
    for (Parameter const &p : schema_.parameters) {
      if (p.access != Access::write) {
        out.emplace_back(p.id, value_of(p.id));
      }
    }
    return out;
  }
  for (Id const &id : ids) {
    bool const known = std::ranges::any_of(schema_.parameters, [&](Parameter const &p) { return p.id == id; });
    if (!known) {
      return std::unexpected{Error{Code::invalid_argument, "soapy: not a parameter", id}};
    }
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// ---- write (§4.2) ----

Result<WriteReport> SoapyDevice::write(Values const &changes, Progress &progress) {
  // Only close/cancel abort a write (§4.1); pause and idle leave it to run.
  StopReason const stop = progress.stop_requested();
  if (stop == StopReason::close || stop == StopReason::cancel) {
    return std::unexpected{Error{Code::cancelled, "soapy: the write was cancelled", {}}};
  }
  WriteReport report;
  Values before;
  for (Parameter const &p : schema_.parameters) {
    before.emplace_back(p.id, value_of(p.id));
  }
  bool channel_changed = false;
  std::size_t new_channel = channel_;
  bool trace_changed = false;
  bool settings_moved = false; // a frequency, gain or antenna write: the buffered samples are stale (§3)

  // The window, RBW and sweep.points entries act on the plugin's state in request order (soapy.md §3b step 1); the
  // derivation of §3b runs once after the loop, and their results are filled in with what the plugin holds afterwards.
  struct WindowEntry {
    std::size_t index;
    double wanted;
    int kind; // 0 start, 1 stop, 2 center, 3 span
  };
  std::vector<WindowEntry> window_entries;
  std::vector<std::size_t> rbw_entries;
  std::vector<std::pair<std::size_t, std::int64_t>> points_entries; // the accepted sweep.points entries: index, the request
  double center = center_hz_;
  double span = span_hz_;
  double rbw_target = rbw_target_hz_;
  bool window_coerced = false;   // an inversion or a clamp: every window entry reads back coerced
  bool window_rejected = false; // a negative span: every window entry is rejected and nothing is sent
  bool window_touched = false;
  bool rbw_touched = false;

  std::vector<WriteResult> results(changes.size());
  for (std::size_t i = 0; i < changes.size(); ++i) {
    auto const &[id, value] = changes[i];
    WriteResult &result = results[i];
    result.id = id;
    auto const number = real_of(value);
    auto const integer = std::get_if<std::int64_t>(&value);
    auto const text = std::get_if<std::string>(&value);
    bool const known = std::ranges::any_of(schema_.parameters, [&](Parameter const &p) { return p.id == id; });

    if (!known) {
      result.outcome = Outcome::rejected;
      result.message = "not a parameter";
    } else if (id.starts_with("info.") || id == "rf.frequency" || id == "rf.sample_rate" || id == "rf.bandwidth" ||
               id == "trace.fft_size") {
      result.outcome = Outcome::rejected;
      result.message = "read-only"; // the derived values of §3b show what the device does; they are not settings
    } else if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span") {
      int const kind = id == "sweep.start" ? 0 : id == "sweep.stop" ? 1 : id == "sweep.center" ? 2 : 3;
      auto const freq_bounds = bounds_of(frequency_range_);
      if (!number || !std::isfinite(*number)) {
        result.outcome = Outcome::rejected;
        result.message = "not a number";
      } else if (kind == 3 && *number < 0) {
        window_rejected = true; // a negative span rejects every window entry (§3b step 1); the others follow below
        result.outcome = Outcome::rejected;
        result.message = "the window must end above its start";
      } else {
        // Device model §4.2: a written edge outside the device's frequency range is coerced to the nearest limit; the
        // request stays as written in the entry, so the result comparison below reports the coercion.
        double const edge = kind != 3 && freq_bounds ? std::clamp(*number, freq_bounds->min, freq_bounds->max) : *number;
        window_entries.push_back(WindowEntry{i, *number, kind});
        window_touched = true;
        if (kind == 0) { // start keeps the stop
          double const stop_now = center + span / 2;
          if (edge > stop_now) { // the written edge wins, the other edge moves to it (smallest span 0)
            span = 0;
            center = edge;
            window_coerced = true;
          } else {
            span = stop_now - edge;
            center = (edge + stop_now) / 2;
            window_coerced = false; // a later edge entry that lands as written ends the collapse
          }
        } else if (kind == 1) { // stop keeps the start
          double const start_now = center - span / 2;
          if (edge < start_now) {
            span = 0;
            center = edge;
            window_coerced = true;
          } else {
            span = edge - start_now;
            center = (start_now + edge) / 2;
            window_coerced = false;
          }
        } else if (kind == 2) { // center keeps the span
          center = edge;
        } else { // span keeps the center
          span = edge;
        }
      }
    } else if (id == "rbw") {
      if (!number || !std::isfinite(*number) || *number <= 0) {
        result.outcome = Outcome::rejected;
        result.message = "not a positive number";
      } else {
        rbw_entries.push_back(i);
        rbw_touched = true;
        rbw_target = *number;
      }
    } else if (id == "ref_level" || id == "display.range") {
      // plugin-side display values (§4): no device call, no settings sequence
      if (!number || !std::isfinite(*number)) {
        result.outcome = Outcome::rejected;
        result.message = "not a number";
      } else {
        if (id == "ref_level") {
          ref_level_ = *number;
        } else {
          display_range_ = *number;
        }
        result.outcome = Outcome::applied;
        result.value = Value{*number};
      }
    } else if (id == "gain") {
      if (!number || !std::isfinite(*number)) {
        result.outcome = Outcome::rejected;
        result.message = "not a number";
      } else if (auto const set =
                     sdr_->set_gain(soapysdr_rx, channel_, std::clamp(*number, gain_range_.min, gain_range_.max));
                 !set) {
        // device model §4.2: a gain outside the device's range is coerced to the nearest limit
        result.outcome = Outcome::rejected;
        result.message = set.error().message;
      } else {
        gain_ = sdr_->get_gain(soapysdr_rx, channel_);
        result.outcome = std::abs(gain_ - *number) <= 1e-6 ? Outcome::applied : Outcome::coerced;
        result.value = Value{gain_};
        settings_moved = true;
      }
    } else if (id.starts_with("gain.")) {
      auto const found = gain_id_to_name_.find(id);
      auto const element = found == gain_id_to_name_.end() ? std::ranges::end(gain_elements_)
                                                           : std::ranges::find(gain_elements_, found->second);
      auto const bounds = element == std::ranges::end(gain_elements_)
                              ? SoapyRange{}
                              : gain_element_ranges_[static_cast<std::size_t>(element - gain_elements_.begin())];
      if (!number || element == std::ranges::end(gain_elements_)) {
        result.outcome = Outcome::rejected;
        result.message = "not a gain element";
      } else if (!std::isfinite(*number)) {
        result.outcome = Outcome::rejected;
        result.message = "not a number";
      } else if (auto const set = sdr_->set_gain(soapysdr_rx, channel_, *element, std::clamp(*number, bounds.min, bounds.max));
                 !set) {
        // device model §4.2: a gain outside the element's range is coerced to the nearest limit
        result.outcome = Outcome::rejected;
        result.message = set.error().message;
      } else {
        element_gains_[*element] = sdr_->get_gain(soapysdr_rx, channel_, *element);
        result.outcome = std::abs(element_gains_[*element] - *number) <= 1e-6 ? Outcome::applied : Outcome::coerced;
        result.value = Value{element_gains_[*element]};
        settings_moved = true;
      }
    } else if (id == "antenna") {
      if (!text || antenna_id_to_name_.find(*text) == antenna_id_to_name_.end()) {
        result.outcome = Outcome::rejected;
        result.message = "not one of the antennas";
      } else if (auto const set = sdr_->set_antenna(soapysdr_rx, channel_, antenna_id_to_name_[*text]); !set) {
        result.outcome = Outcome::rejected;
        result.message = set.error().message;
      } else {
        antenna_ = sdr_->get_antenna(soapysdr_rx, channel_);
        // the read-back decides applied or coerced (device model §4.2), not the request alone
        auto const found = antenna_name_to_id_.find(antenna_);
        result.outcome = found != antenna_name_to_id_.end() && found->second == *text ? Outcome::applied : Outcome::coerced;
        result.value = found != antenna_name_to_id_.end() ? Value{found->second} : Value{}; // as value_of reports it (§4)
        settings_moved = true;
      }
    } else if (id == "channel") {
      if (!integer) {
        result.outcome = Outcome::rejected;
        result.message = "not an integer";
      } else {
        // Device model §4.2: a channel outside the device's channels is coerced to the nearest limit.
        std::int64_t const clamped = std::clamp<std::int64_t>(*integer, 0, static_cast<std::int64_t>(num_channels_) - 1);
        new_channel = static_cast<std::size_t>(clamped);
        result.outcome = clamped == *integer ? Outcome::applied : Outcome::coerced;
        result.value = Value{clamped};
        // The rebuild happens here, so the entries after it in the same write reach the new channel (§4.2: in order).
        if (new_channel != channel_) {
          if (auto const switched = switch_channel(new_channel); !switched) {
            return std::unexpected(switched.error());
          }
          channel_changed = true;
        }
      }
    } else if (id == "trace.window") {
      if (!text || (*text != "rectangle" && *text != "hann" && *text != "blackman_harris")) {
        result.outcome = Outcome::rejected;
        result.message = "not one of the windows";
      } else {
        window_ = *text == "rectangle" ? Window::rectangle : (*text == "hann" ? Window::hann : Window::blackman_harris);
        trace_changed = true;
        result.outcome = Outcome::applied;
        result.value = value_of(id);
      }
    } else if (id == "sweep.points") {
      if (!integer) {
        result.outcome = Outcome::rejected;
        result.message = "not an integer";
      } else {
        // Device model §4.2: coerced to the nearest limit; plugin-side (§3), the request is then capped by the window's
        // bin count — one bin per point above it; the cap is filled in after the derivation, with the window and RBW
        // entries, so a combined write reports the window it ends on.
        points_ = std::clamp<std::int64_t>(*integer, 101, static_cast<std::int64_t>(max_trace_points));
        points_entries.emplace_back(i, *integer);
      }
    } else if (id == "detector") {
      if (!text || (*text != "peak" && *text != "neg_peak" && *text != "sample" && *text != "rms")) {
        result.outcome = Outcome::rejected;
        result.message = "not one of the detectors";
      } else {
        detector_ = *text;
        result.outcome = Outcome::applied;
        result.value = value_of(id);
      }
    } else if (id == "trace[1].mode") {
      if (!text || (*text != "clear_write" && *text != "max_hold" && *text != "min_hold" && *text != "average")) {
        result.outcome = Outcome::rejected;
        result.message = "not one of the trace modes";
      } else {
        trace_mode_ = *text;
        clear_trace_hold(); // a mode write restarts the hold and average (§3)
        result.outcome = Outcome::applied;
        result.value = value_of(id);
      }
    } else if (id == "trace[1].average_count") {
      if (!integer) {
        result.outcome = Outcome::rejected;
        result.message = "not an integer";
      } else {
        // device model §4.2: coerced to the nearest limit
        std::int64_t const clamped = std::clamp<std::int64_t>(*integer, 1, 1000);
        average_count_ = clamped;
        result.outcome = clamped == *integer ? Outcome::applied : Outcome::coerced;
        result.value = Value{clamped};
      }
    } else {
      result.outcome = Outcome::rejected;
      result.message = "not writable";
    }
  }

  if (window_rejected) {
    center = center_hz_; // the partial window state is dropped: a negative span sends nothing (§3b step 1)
    span = span_hz_;
  }
  // The derivation of §3b runs once per write that touched the window or the RBW; a rejected window with an RBW entry
  // still derives, on the window the plugin holds.
  bool derived_ok = false;
  std::optional<Derivation> derivation;
  std::string derive_error;
  if ((window_touched || rbw_touched) && (!window_rejected || rbw_touched)) {
    derivation = window_rejected ? derive_window(center_hz_, span_hz_, rbw_target) : derive_window(center, span, rbw_target);
    if (!derivation->ok) {
      derive_error = derivation->rejection;
    } else if (apply_derivation(*derivation, derive_error)) {
      derived_ok = true;
    } else {
      // a failed Set rejects the entries; the settings are re-read, so a read shows what the device holds (§3b step 6)
      frequency_ = sdr_->get_frequency(soapysdr_rx, channel_);
      sample_rate_ = sdr_->get_sample_rate(soapysdr_rx, channel_);
      bandwidth_ = sdr_->get_bandwidth(soapysdr_rx, channel_);
    }
  }
  if (derived_ok) {
    center_hz_ = derivation->center;
    span_hz_ = derivation->span;
    rbw_target_hz_ = rbw_target;
    stepped_ = derivation->stepped;
    if (derivation->fft_size != fft_size_) {
      fft_size_ = derivation->fft_size;
      read_block_ = static_cast<std::size_t>(fft_size_);
      prepare_trace();
    }
    settings_moved = true; // the LO moved with the window: the buffered samples are stale (§3)
  }

  // The window and RBW results: each entry is compared with what the plugin holds after the derivation (§3b).
  double const final_start = center_hz_ - span_hz_ / 2;
  double const final_stop = center_hz_ + span_hz_ / 2;
  for (WindowEntry const &entry : window_entries) {
    WriteResult &result = results[entry.index];
    if (window_rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
      continue;
    }
    if (!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    double const held = entry.kind == 0   ? final_start
                        : entry.kind == 1 ? final_stop
                        : entry.kind == 2 ? center_hz_
                                          : span_hz_;
    result.outcome = window_coerced || !values_equal(entry.wanted, held) ? Outcome::coerced : Outcome::applied;
    result.value = Value{held};
  }
  double const resolved_rbw = sample_rate_ > 0 && fft_size_ > 0 ? enbw_of(window_) * sample_rate_ / static_cast<double>(fft_size_) : 0.0;
  for (std::size_t index : rbw_entries) {
    WriteResult &result = results[index];
    if (!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(resolved_rbw, rbw_target) ? Outcome::applied : Outcome::coerced;
    result.value = Value{resolved_rbw};
  }
  // The sweep.points results: the cap is the window's bin count as the plugin holds it after the derivation, so a
  // combined window write reports the count the delivered frame carries (device model: the value is as read back).
  for (auto const &[index, wanted] : points_entries) {
    WriteResult &result = results[index];
    std::int64_t const applied = std::min(points_, static_cast<std::int64_t>(frame_bin_count()));
    result.outcome = applied == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{applied};
  }
  report.results = std::move(results);

  // A trace parameter change re-sizes the buffers (§3).
  if (trace_changed) {
    read_block_ = static_cast<std::size_t>(fft_size_);
    prepare_trace();
  }
  // The buffered samples of a frequency, gain or antenna write carry the old settings: drop what is older than the stream
  // time now (§3). A rate write needs none of this — the driver restarts its own stream (Settings.cpp setSampleRate).
  if (settings_moved && stream_ != nullptr) {
    stale_before_ns_ = sdr_->stream_time_ns(stream_);
  }

  // Report what changed, by id: a channel write rebuilt the schema, so the old schema's order and size are not it (§4.2).
  bool shapes_changed = false;
  for (Parameter const &p : schema_.parameters) {
    Value const now = value_of(p.id);
    Value const was = [&]() -> Value {
      auto const found = std::ranges::find_if(before, [&](auto const &entry) { return entry.first == p.id; });
      return found == before.end() ? Value{} : found->second;
    }();
    if (!value_equals(now, was)) {
      report.changed.emplace_back(p.id, now);
      shapes_changed = shapes_changed || p.shapes_data;
    }
  }
  report.schema_changed = channel_changed; // the new channel's ranges, gain elements and antennas are in the schema (§7)
  if (shapes_changed) {
    ++settings_sequence_;
    provenance_valid_ = false; // the frames of the new run carry the new values (§3)
  }
  report.settings_sequence = settings_sequence_;
  return report;
}

Result<Values> SoapyDevice::run(Id const &action, Values const &, Progress &) {
  return std::unexpected{Error{Code::unsupported, "soapy: unknown action " + action, action}};
}

// ---- acquire (§3) ----

Frame SoapyDevice::make_iq_frame(std::size_t count, bool gap) {
  Frame frame;
  frame.stream = "iq";
  frame.settings_sequence = settings_sequence_;
  double const block_s = sample_rate_ > 0 ? static_cast<double>(count) / sample_rate_ : 0;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(block_s));
  frame.x = Axis{Grid{iq_time_s_, iq_time_s_ + block_s, static_cast<std::uint32_t>(count)}, "s"};
  frame.gap = gap;
  frame.provenance = provenance_now();
  std::vector<std::complex<float>> samples(read_buffer_.begin(), read_buffer_.begin() + static_cast<long>(count));
  frame.channels.push_back(Channel{Id{"rx[1]"}, "", std::move(samples)});
  return frame;
}

Frame SoapyDevice::make_trace_frame(std::size_t count, bool gap) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence_;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  // The FFT of the block: window, radix-2, fft-shift, magnitude in dBFS (§3). No allocation but the frame's own data.
  std::copy_n(read_buffer_.begin(), static_cast<long>(count), fft_buffer_.begin());
  apply_window(fft_buffer_, window_table_);
  radix2_fft(fft_buffer_);
  fft_shift(fft_buffer_);
  std::vector<float> magnitude = magnitude_dbfs(fft_buffer_, window_gain_);
  // The FFT is cropped to the sweep window (§3b step 7): the frame's x axis is exactly start…stop, the window itself; a
  // window that holds no bin centre — one narrower than a bin, including the zero span — delivers the single bin centre
  // nearest start.
  double const start = center_hz_ - span_hz_ / 2;
  double const stop = center_hz_ + span_hz_ / 2;
  std::size_t first = 0;
  std::size_t last = magnitude.size() - 1;
  if (sample_rate_ > 0 && fft_size_ > 0) {
    CropIndices const crop = crop_indices(frequency_, start, stop);
    first = crop.first;
    last = crop.last;
  }
  std::vector<float> cropped(magnitude.begin() + static_cast<long>(first), magnitude.begin() + static_cast<long>(last) + 1);
  // The detector combines the cropped bins into the frame's points, and the trace mode acts on the whole frame (§3).
  std::size_t const points = std::min<std::size_t>(static_cast<std::size_t>(points_), cropped.size());
  std::vector<float> detected = detect_points(cropped, detector_, points);
  apply_trace_mode(detected);
  frame.x = Axis{Grid{start, stop, static_cast<std::uint32_t>(detected.size())}, "Hz"};
  frame.gap = gap;
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{Id{"trace[1]"}, "dBFS", std::move(detected)});
  return frame;
}

// One acquire of a window wider than one capture (§3b step 8): the window in equal sub-windows, each on its own LO,
// stitched into one trace frame. The iq stream delivers nothing while the LO jumps between steps. A write or a stop drops
// the partial sweep — no frame is delivered — and the next acquire starts the sweep again.
Result<void> SoapyDevice::acquire_stepped(Sink &sink) {
  for (;;) {
    StopReason const stop = sink.stop_requested();
    if (stop != StopReason::none) {
      if (stop == StopReason::close) {
        return std::unexpected{Error{Code::cancelled, "soapy: acquire was ended by close", {}}};
      }
      if (stop == StopReason::idle) {
        // Nobody watches: stop the hardware stream (device model §4.5); the next acquire re-activates it.
        if (stream_active_) {
          if (auto const deactivated = sdr_->deactivate_stream(stream_); !deactivated) {
            return std::unexpected(deactivated.error());
          }
          stream_active_ = false;
        }
      }
      return {}; // pause keeps the stream running without aborting it (§4.5)
    }
    if (settings_sequence_ != stream_sequence_) {
      stream_sequence_ = settings_sequence_;
      provenance_valid_ = false; // the frame of the new run carries the new values (§3)
      stale_before_ns_ = 0;
    }
    double const enbw = enbw_of(window_);
    double const guard = lo_guard_hz + lo_guard_bins * rbw_target_hz_ / enbw;
    // The LO sits at least the near-LO strip below its sub-window when that strip fits the step rate, keeping the
    // biased near-LO region out of the frame (§3b step 8); a step rate too low for the strip keeps the ordinary guard.
    double const lo_dist =
        sample_rate_ * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
    double const sub_width = sample_rate_ > 0 ? sample_rate_ * usable_band_fraction / 2 - lo_dist : 0;
    std::size_t const n_steps =
        sub_width > 0 && span_hz_ > 0 ? static_cast<std::size_t>(std::ceil(span_hz_ / sub_width)) : 1;
    double const start = center_hz_ - span_hz_ / 2;
    double const stop_hz = center_hz_ + span_hz_ / 2;
    auto const freq_bounds = bounds_of(frequency_range_);
    std::vector<float> bins;
    bool dropped = false;
    for (std::size_t step = 0; step < n_steps; ++step) {
      StopReason const step_stop = sink.stop_requested(); // the stop is seen between the steps (§3)
      if (step_stop != StopReason::none) {
        dropped = true;
        break;
      }
      double const sub_start = start + span_hz_ * static_cast<double>(step) / static_cast<double>(n_steps);
      double const sub_stop = start + span_hz_ * static_cast<double>(step + 1) / static_cast<double>(n_steps);
      // The LO sits outside the sub-window, below it when that is inside the range, else above it (§3b step 3).
      double const lo =
          freq_bounds.has_value() && sub_start - lo_dist >= freq_bounds->min ? sub_start - lo_dist : sub_stop + lo_dist;
      if (auto const r = sdr_->set_frequency(soapysdr_rx, channel_, lo); !r) {
        return std::unexpected(r.error());
      }
      stale_before_ns_ = sdr_->stream_time_ns(stream_); // the blocks before this stream time carry the previous LO (§3)
      // The step's one block, dropping the stale samples and seeing the stop within the read (§3).
      std::size_t count = 0;
      bool read_error = false;
      Error read_err{Code::device_error, {}, {}};
      for (;;) {
        StopReason const read_stop = sink.stop_requested();
        if (read_stop != StopReason::none) {
          dropped = true;
          break;
        }
        void *const target = cs16_ ? static_cast<void *>(cs16_buffer_.data()) : static_cast<void *>(read_buffer_.data());
        StreamRead const read = sdr_->read_stream(stream_, target, read_block_, read_timeout_us);
        if (read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
          continue; // no data yet or samples were lost: retry within the stop slices (§3)
        }
        if (read.result < 0) {
          read_error = true;
          read_err = Error{(read.result == soapysdr_stream_error || read.result == soapysdr_corruption)
                             ? Code::io_error
                             : (read.result == soapysdr_not_supported ? Code::unsupported : Code::device_error),
                           "soapy: readStream failed with code " + std::to_string(read.result), {}};
          break;
        }
        count = static_cast<std::size_t>(read.result);
        if (count == 0) {
          continue;
        }
        if (cs16_) {
          // The module's CS16 path memcpy's raw int16 I/Q pairs; convert to full-scale complex floats (§6d).
          for (std::size_t n = 0; n < count; ++n) {
            read_buffer_[n] = std::complex<float>(static_cast<float>(cs16_buffer_[2 * n]) / cs16_full_scale,
                                                  static_cast<float>(cs16_buffer_[2 * n + 1]) / cs16_full_scale);
          }
        }
        bool const stale = stale_before_ns_ != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns_;
        if (stale) {
          continue; // this block still carries the settings before the write (§3)
        }
        stale_before_ns_ = 0;
        break;
      }
      if (dropped) {
        break;
      }
      if (read_error) {
        return std::unexpected(read_err);
      }
      // The FFT of the block, cropped to the sub-window (§3b step 7, per step) and appended to the frame's bins; a
      // sub-window that holds no bin centre delivers the single bin centre nearest its start.
      std::copy_n(read_buffer_.begin(), static_cast<long>(count), fft_buffer_.begin());
      apply_window(fft_buffer_, window_table_);
      radix2_fft(fft_buffer_);
      fft_shift(fft_buffer_);
      std::vector<float> const magnitude = magnitude_dbfs(fft_buffer_, window_gain_);
      CropIndices const crop = crop_indices(lo, sub_start, sub_stop);
      bins.insert(bins.end(), magnitude.begin() + static_cast<long>(crop.first),
                 magnitude.begin() + static_cast<long>(crop.last) + 1);
      sink.report(static_cast<double>(step + 1) / static_cast<double>(n_steps), "sweep"); // the sweep's progress (§3)
    }
    if (dropped) {
      continue; // the partial sweep is dropped; the top of the loop sees the stop and returns
    }
    sink.frame(make_stepped_trace_frame(start, stop_hz, std::move(bins)));
  }
}

Frame SoapyDevice::make_stepped_trace_frame(double start, double stop, std::vector<float> bins) {
  Frame frame;
  frame.stream = "trace";
  frame.settings_sequence = settings_sequence_;
  frame.time = std::chrono::system_clock::now();
  frame.time_start = frame.time;
  // The detector combines the stitched bins into the frame's points, and the trace mode acts on the whole frame (§3).
  std::size_t const points = std::min<std::size_t>(static_cast<std::size_t>(points_), bins.size());
  std::vector<float> detected = detect_points(bins, detector_, points);
  apply_trace_mode(detected);
  frame.x = Axis{Grid{start, stop, static_cast<std::uint32_t>(detected.size())}, "Hz"};
  frame.gap = false;
  frame.provenance = provenance_now();
  frame.channels.push_back(Channel{Id{"trace[1]"}, "dBFS", std::move(detected)});
  return frame;
}

Result<void> SoapyDevice::acquire(Sink &sink) {
  if (stream_ == nullptr || !stream_active_) {
    // The rate and the bandwidth the window derives go with the stream's moment (§2c): SoapyLMS7 needs the rate
    // configured before activateStream, and the open wrote neither.
    if (auto const ok = apply_stream_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (stream_ == nullptr) {
    if (auto const opened = setup_and_activate(true); !opened) {
      return std::unexpected(opened.error());
    }
  } else if (!stream_active_) {
    if (auto const activated = sdr_->activate_stream(stream_); !activated) {
      return std::unexpected(activated.error());
    }
    stream_active_ = true;
  }
  if (stepped_) {
    return acquire_stepped(sink); // the window is wider than one capture: swept in LO steps into one frame (§3b step 8)
  }
  for (;;) {
    StopReason const stop = sink.stop_requested();
    if (stop != StopReason::none) {
      if (stop == StopReason::close) {
        return std::unexpected{Error{Code::cancelled, "soapy: acquire was ended by close", {}}};
      }
      if (stop == StopReason::idle) {
        // Nobody watches: stop the hardware stream (device model §4.5); the next acquire re-activates it.
        if (stream_active_) {
          if (auto const deactivated = sdr_->deactivate_stream(stream_); !deactivated) {
            return std::unexpected(deactivated.error());
          }
          stream_active_ = false;
        }
      }
      return {}; // pause keeps the stream running without aborting it (§4.5)
    }
    if (settings_sequence_ != stream_sequence_) {
      stream_sequence_ = settings_sequence_;
      iq_time_s_ = 0; // the iq stream restarts and x starts again at 0 (§6.3)
      gap_pending_ = false;
      last_trace_s_ = -trace_min_interval_s;
      have_stream_time_ = false; // the restarted run has a clock of its own
      provenance_valid_ = false;
    }
    void *const read_target = cs16_ ? static_cast<void *>(cs16_buffer_.data()) : static_cast<void *>(read_buffer_.data());
    StreamRead const read = sdr_->read_stream(stream_, read_target, read_block_, read_timeout_us);
    if (read.result == soapysdr_overflow) {
      // Samples were lost before the next block: mark it gap and skip one block of iq time (§3); the stream clock is
      // re-baselined, so the jump check does not count the same loss a second time.
      gap_pending_ = true;
      have_stream_time_ = false;
      iq_time_s_ += sample_rate_ > 0 ? static_cast<double>(read_block_) / sample_rate_ : 0;
      continue;
    }
    if (read.result == soapysdr_timeout) {
      continue; // no data yet; retry within the stop slices
    }
    if (read.result < 0) {
      // map the SoapySDR error code (§3): stream/corruption are I/O, not-supported is unsupported, the rest device errors
      Code const code = (read.result == soapysdr_stream_error || read.result == soapysdr_corruption)
                          ? Code::io_error
                          : (read.result == soapysdr_not_supported ? Code::unsupported : Code::device_error);
      return std::unexpected{Error{code, "soapy: readStream failed with code " + std::to_string(read.result), {}}};
    }
    std::size_t const count = static_cast<std::size_t>(read.result);
    if (count == 0) {
      continue;
    }
    if (cs16_) {
      // The module's CS16 path memcpy's raw int16 I/Q pairs; convert to the full-scale complex floats the Device model
      // delivers (§6d), so the frames and the FFT see the same buffer as on a CF32 stream.
      for (std::size_t n = 0; n < count; ++n) {
        read_buffer_[n] = std::complex<float>(static_cast<float>(cs16_buffer_[2 * n]) / cs16_full_scale,
                                              static_cast<float>(cs16_buffer_[2 * n + 1]) / cs16_full_scale);
      }
    }
    double const block_s = sample_rate_ > 0 ? static_cast<double>(count) / sample_rate_ : 0;
    long long const half_sample_ns = sample_rate_ > 0 ? static_cast<long long>(0.5e9 / sample_rate_) : 0;
    bool const stale = stale_before_ns_ != 0 && read.time_ns > 0 && read.time_ns < stale_before_ns_;
    // The driver's own clock: a jump of more than half a sample means samples were dropped, and readStream never says so
    // (§3); the frame's time moves by the real jump.
    if (have_stream_time_ && read.time_ns > 0 && expected_time_ns_ > 0 && read.time_ns - expected_time_ns_ > half_sample_ns) {
      gap_pending_ = true;
      iq_time_s_ += static_cast<double>(read.time_ns - expected_time_ns_) / 1e9;
    }
    if (read.time_ns > 0) {
      expected_time_ns_ = read.time_ns + static_cast<long long>(block_s * 1e9);
      have_stream_time_ = true;
    }
    if (stale) {
      continue; // this block still carries the settings before the write (§3)
    }
    stale_before_ns_ = 0;
    bool const gap = gap_pending_;
    gap_pending_ = false;
    sink.frame(make_iq_frame(count, gap));
    // One trace frame per 1/30 s of stream time at most; the iq frames stay complete (§3).
    if (count == static_cast<std::size_t>(fft_size_) && iq_time_s_ - last_trace_s_ >= trace_min_interval_s) {
      last_trace_s_ = iq_time_s_;
      sink.frame(make_trace_frame(count, gap));
    }
    iq_time_s_ += block_s;
  }
}

} // namespace

Result<std::unique_ptr<Device>> open_soapy(std::unique_ptr<Soapy> sdr, Host &host, Progress &progress, Clock const &clock,
                                           std::string const &stream_format) {
  auto device = std::make_unique<SoapyDevice>(std::move(sdr), stream_format);
  progress.busy_until(clock.now() + std::chrono::seconds(10), "opening the SDR");
  auto const initialized = device->initialize(progress);
  progress.not_busy();
  if (!initialized) {
    return std::unexpected(initialized.error());
  }
  return device;
}

// ---- driver ----

SoapyDriver::SoapyDriver(EnumerateFn enumerate) : enumerate_(enumerate) {}

std::string_view SoapyDriver::name() const {
  return "soapy";
}

std::vector<Found> SoapyDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for (std::string const &driver : drivers_) {
    if (clock_.now() >= context.deadline) {
      break; // discovery returns by the deadline with what it has (device model §10)
    }
    // Only the drivers in the list are enumerated, so no other module opens a device (§1).
    for (auto const &info : enumerate_(driver)) {
      auto const driver_it = info.find("driver");
      std::string const found_driver = driver_it != info.end() ? driver_it->second : driver;
      auto const serial_it = info.find("serial");
      std::string const serial = serial_it != info.end() ? serial_it->second : std::string{};
      auto const uri_it = info.find("uri");
      std::string const uri = uri_it != info.end() ? uri_it->second : std::string{};
      // The label is the enumeration's name plus the serial, or its label when it carries no name — the plutosdr module's,
      // which shows the transport in it (§6a).
      auto const name_it = info.find("name");
      auto const label_it = info.find("label");
      std::string label;
      if (name_it != info.end()) {
        label = name_it->second;
      } else if (label_it != info.end()) {
        label = label_it->second;
      } else {
        label = found_driver;
      }
      std::string address = "soapy:driver=" + found_driver;
      if (!serial.empty()) {
        address += ",serial=" + serial;
      }
      if (!uri.empty()) {
        address += ",uri=" + uri;
      }
      Found entry;
      entry.address = std::move(address);
      entry.label = label + (serial.empty() ? "" : " " + serial);
      entry.serial = serial;
      entry.in_use = std::ranges::find(context.open, entry.address) != context.open.end();
      if (std::none_of(found.begin(), found.end(), [&](Found const &f) { return f.address == entry.address; })) {
        found.push_back(std::move(entry));
      }
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> SoapyDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  if (parsed->plugin != "soapy") {
    return std::unexpected{Error{Code::invalid_argument, "not a soapy address: " + std::string{address}, {}}};
  }
  if (!parsed->options.empty()) {
    return std::unexpected{Error{Code::invalid_argument, "soapy has no address option " + parsed->options.begin()->first, {}}};
  }
  // The locator is "driver=<driver>[,serial=<serial>][,uri=<uri>]" (doc/plugins/soapy.md §1, §6a).
  std::string driver;
  std::optional<std::string> serial;
  std::optional<std::string> uri;
  std::string const locator = parsed->locator;
  std::size_t start = 0;
  while (start <= locator.size()) {
    std::size_t const comma = locator.find(',', start);
    std::string_view const part = std::string_view{locator}.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!part.empty()) {
      auto const eq = part.find('=');
      if (eq != std::string_view::npos) {
        std::string const key{part.substr(0, eq)};
        std::string const value{part.substr(eq + 1)};
        if (key == "driver") {
          driver = value;
        } else if (key == "serial") {
          serial = value;
        } else if (key == "uri") {
          uri = value;
        } else {
          return std::unexpected{Error{Code::invalid_argument, "soapy has no locator key " + key, {}}};
        }
      }
    }
    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
  if (driver.empty()) {
    return std::unexpected{Error{Code::invalid_argument, "soapy: the address names no driver", {}}};
  }
  // Only the drivers the plugin lists are opened, so an address cannot reach another module's device (§1).
  if (std::ranges::find(drivers_, driver) == drivers_.end()) {
    return std::unexpected{Error{Code::invalid_argument, "soapy: the plugin does not open the driver " + driver, {}}};
  }
  auto sdr = make_soapy_sdr(driver, serial, uri);
  if (!sdr) {
    return std::unexpected(sdr.error());
  }
  // The RX wire format this driver keeps, decided by the measurements of soapy.md §5 and §6d.
  auto const format_it = stream_formats_.find(driver);
  std::string const stream_format = format_it != stream_formats_.end() ? format_it->second : std::string{"CF32"};
  return open_soapy(std::move(*sdr), host, progress, clock_, stream_format);
}

} // namespace rfbench::plugins::soapy