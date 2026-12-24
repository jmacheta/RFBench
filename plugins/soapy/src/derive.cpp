// The derivation of the soapy plugin: the window, the LO placed outside it, the sample rate and bandwidth that hold it,
// the FFT size the RBW sets, and the crop arithmetic the frames and the schema read.

#include "soapy_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

constexpr int fft_size_min_exp = 8;  // 256
constexpr int fft_size_max_exp = 14; // 16384

// The step rate of the plutosdr driver's wide windows: its data link sustains 8 MS/s, and at the device's highest rate
// the driver buffer overflows between steps and corrupts the blocks (measured 2026-12-12), so it steps at the sustained
// rate; every other driver steps at its highest sample rate.
constexpr double plutosdr_step_rate_hz = 8e6;
// The highest rate of the LimeSDR's two channels together. Above it the link drops samples inside the blocks, and a tone
// smears over the trace (measured 2026-12-23).
constexpr double lime_mimo_rate_hz = 30.72e6;

} // namespace

// The overall bounds of a range list, or nothing when the list is empty (a write is then rejected).
std::optional<Bounds> bounds_of(SoapyRangeList const &list) {
  if(list.empty()) {
    return std::nullopt;
  }
  Bounds bounds{.min = list.front().min, .max = list.front().max};
  for(SoapyRange const &range : list) {
    bounds.min = std::min(bounds.min, range.min);
    bounds.max = std::max(bounds.max, range.max);
  }
  return bounds;
}

// The derivation: the window, the LO outside it, the sample rate that holds the window in the usable band (or the step
// rate when it is wider than one capture), the bandwidth that follows the rate and the FFT size the RBW sets within the
// point cap.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the three doubles are the window's center, span and the requested RBW; every call names them
Derivation SoapyDevice::derive_window(double center, double span, double rbw) const {
  Derivation derived;
  derived.center = center;
  derived.span = span;
  double const enbw = enbw_of(effective_window());
  double const guard = lo_guard_hz + (lo_guard_bins * rbw / enbw);
  // The smallest FFT must still resolve the RBW, so a narrow window with a wide RBW raises the rate
  double const rbw_rate = static_cast<double>(1U << static_cast<unsigned>(fft_size_min_exp)) * rbw / enbw;
  if(tracking() && span <= 0) {
    derived.rejection = "tracking needs a frequency span";
    return derived;
  }
  if(!derive_rate(derived, guard, rbw_rate)) {
    return derived;
  }
  derive_bandwidth(derived);
  if(!derive_lo(derived, guard)) {
    return derived;
  }
  derive_fft_size(derived, enbw, rbw);
  derived.ok = true;
  return derived;
}

// The sample rate the window needs: the device's highest rate when the window is wider than one capture — swept in LO
// steps — except the plutosdr (driver key "PlutoSDR"), whose 8 MS/s link cannot drain a 61.44 MS/s capture (measured
// 2026-12-12); else the smallest achievable rate at or above f_min, which holds the window and lets the smallest FFT
// resolve the RBW, so a rate inside a range gap moves to the next range above it. With the rate's auto off, the fixed
// rate is written whatever the span and the window never steps: a span wider than the usable band holds is coerced to
// one capture around the same center. False with the rejection when no range holds the window.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the guard and the RBW rate are named at the one call
bool SoapyDevice::derive_rate(Derivation &derived, double guard, double rbw_rate) const {
  auto rate_bounds = bounds_of(sample_rate_range);
  if(rate_bounds.has_value() && rate_limited_by_output()) {
    rate_bounds->max = std::min(rate_bounds->max, plutosdr_tx_rate_hz);
  }
  if(!sample_rate_auto) {
    derived.rate = rate_bounds.has_value() ? std::clamp(fixed_sample_rate, rate_bounds->min, rate_bounds->max) : fixed_sample_rate;
    if(derived.rate <= 0) {
      derived.rejection = "the fixed sample rate is not usable";
      return false;
    }
    double const max_span = std::max(0.0, (derived.rate * usable_band_fraction / 2) - guard);
    derived.stepped = tracking(); // a tracking sweep steps at any rate
    if(!derived.stepped && derived.span > max_span) {
      derived.span = max_span;
      derived.span_coerced = true;
    }
    return true;
  }
  if(mimo && rate_bounds.has_value() && driver == "lime") {
    rate_bounds->max = std::min(rate_bounds->max, lime_mimo_rate_hz);
  }
  if(tracking() && rate_bounds.has_value()) {
    derived.stepped = true;
    derived.rate = driver == "lime" ? std::min(rate_bounds->max, lime_tracking_rate_hz) : rate_bounds->max;
    return true;
  }
  if(rate_bounds.has_value() && derived.span > std::max(0.0, (rate_bounds->max * usable_band_fraction / 2) - guard)) {
    derived.stepped = true;
    derived.rate = rate_bounds->max;
    if(driver_key == "PlutoSDR") {
      derived.rate = std::min(derived.rate, plutosdr_step_rate_hz);
    }
    return true;
  }
  // the RBW never raises the plutosdr above the 8 MS/s its link sustains: a wider RBW is coerced there
  double const rbw_floor = driver_key == "PlutoSDR" ? std::min(rbw_rate, plutosdr_step_rate_hz) : rbw_rate;
  double const f_min = std::max(2 * (derived.span + guard) / usable_band_fraction, rbw_floor);
  if(!rate_bounds.has_value()) {
    derived.rate = f_min;
    return true;
  }
  double const f_target = std::min(f_min, rate_bounds->max);
  for(SoapyRange const &range : sample_rate_range) {
    if(range.max >= f_target) {
      double const candidate = std::max(range.min, f_target);
      if(derived.rate == 0 || candidate < derived.rate) {
        derived.rate = candidate;
      }
    }
  }
  if(derived.rate == 0) { // a guard against a device that reports no usable range
    derived.rejection = "the window needs a sample rate above the device's range";
    return false;
  }
  return true;
}

// The bandwidth that follows the rate: the smallest achievable value at or above it, else the device's highest. With
// the bandwidth's auto off, the fixed bandwidth is written instead — the receive filter the user picks, with no
// coupling to the window or the rate.
void SoapyDevice::derive_bandwidth(Derivation &derived) const {
  if(!bandwidth_auto) {
    derived.bandwidth = fixed_bandwidth;
    return;
  }
  auto const bw_bounds = bounds_of(bandwidth_range);
  if(!bw_bounds.has_value()) {
    derived.bandwidth = derived.rate;
    return;
  }
  bool found = false;
  for(SoapyRange const &range : bandwidth_range) {
    if(range.max >= derived.rate) {
      double const candidate = std::max(range.min, derived.rate);
      if(!found || candidate < derived.bandwidth) {
        derived.bandwidth = candidate;
        found = true;
      }
    }
  }
  if(!found) {
    derived.bandwidth = bw_bounds->max;
  }
}

// The LO sits outside the window, at start − lo_dist or stop + lo_dist, inside the device's frequency range; for a
// stepped window lo_dist is the 6 MHz near-LO strip, so derived.lo is the first step's LO, the one rf.frequency reads
// back. False with the rejection when neither side fits the range.
bool SoapyDevice::derive_lo(Derivation &derived, double guard) const {
  double const start = derived.center - (derived.span / 2);
  double const stop = derived.center + (derived.span / 2);
  // The same lo_dist acquire_stepped places each step's LO at: the near-LO strip when the step rate holds it, else the guard.
  double const lo_dist = derived.stepped && derived.rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  auto const freq_bounds = bounds_of(frequency_range);
  if(!freq_bounds.has_value()) {
    derived.lo = start - lo_dist;
    return true;
  }
  if(start - lo_dist >= freq_bounds->min) {
    derived.lo = start - lo_dist;
    return true;
  }
  if(stop + lo_dist <= freq_bounds->max) {
    derived.lo = stop + lo_dist;
    return true;
  }
  derived.rejection = "the SDR cannot place its LO around the window";
  return false;
}

// The FFT size: the power of two closest to ENBW · rate / rbw on a log scale, within the limits. An RBW that would give
// more than max_trace_points points is coerced up, which lowers the FFT size to the largest power of two whose span ·
// fft_size / rate still fits.
void SoapyDevice::derive_fft_size(Derivation &derived, double enbw, double rbw) {
  int const exponent = std::clamp(static_cast<int>(std::lround(std::log2(enbw * derived.rate / rbw))), fft_size_min_exp, fft_size_max_exp);
  derived.fft_size = static_cast<std::int64_t>(1ULL << static_cast<unsigned>(exponent));
  if(derived.span > 0 && derived.rate > 0) {
    double const max_fft = static_cast<double>(max_trace_points) * derived.rate / derived.span;
    if(max_fft < static_cast<double>(derived.fft_size)) {
      int const capped = std::clamp(static_cast<int>(std::floor(std::log2(max_fft))), fft_size_min_exp, fft_size_max_exp);
      derived.fft_size = static_cast<std::int64_t>(1ULL << static_cast<unsigned>(capped));
    }
  }
}

// Sets the receive filter; one the device cannot tune gets the next wider one. The LMS7002M fails now and then to lock the
// clock it tunes the filter with between 30 and 34 MHz.
Result<void> SoapyDevice::set_receive_bandwidth(std::size_t channel_index, double wanted) {
  constexpr double wider = 1.2; // from anywhere in that band to beyond it
  auto const tune = [&] {
    auto const set = sdr->set_bandwidth(soapysdr_rx, channel_index, wanted);
    auto const bounds = bounds_of(bandwidth_range);
    if(set.has_value() || !bounds.has_value() || wanted * wider > bounds->max) {
      return set;
    }
    return sdr->set_bandwidth(soapysdr_rx, channel_index, wanted * wider);
  };
  // the Lime keeps its filter as it is when the bandwidth does not change
  return sdr->get_bandwidth(soapysdr_rx, channel_index) == wanted ? tune() : with_filter_gain(channel_index, tune);
}

// Below 30 MHz LimeSuite mixes digitally, and a tune there or back from there tunes the receive filter anew.
Result<void> SoapyDevice::tune_receiver(std::size_t channel_index, double lo_hz) {
  constexpr double lime_lo_min_hz = 30e6;
  auto const tune = [&] { return sdr->set_frequency(soapysdr_rx, channel_index, lo_hz); };
  if(driver != "lime" || std::min(lo_hz, sdr->get_frequency(soapysdr_rx, channel_index)) >= lime_lo_min_hz) {
    return tune();
  }
  return with_filter_gain(channel_index, tune);
}

// LimeSuite tunes the receive filter for the TIA gain in force at that moment and leaves it there when the gain changes:
// tuned with the TIA at its lowest, the levels at its higher gains read about 2 dB low. Held at the top while the filter
// is tuned, the level at a gain does not depend on what the gain was at the last tune.
Result<void> SoapyDevice::with_filter_gain(std::size_t channel_index, std::function<Result<void>()> const &tune) {
  auto const element = std::ranges::find(gain_elements, std::string{"TIA"});
  if(driver != "lime" || element == gain_elements.end()) {
    return tune();
  }
  double const top = gain_element_ranges[static_cast<std::size_t>(element - gain_elements.begin())].max;
  double const held = sdr->get_gain(soapysdr_rx, channel_index, *element);
  if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, *element, top); !set.has_value()) {
    return set;
  }
  auto const done = tune();
  auto const restored = sdr->set_gain(soapysdr_rx, channel_index, *element, held);
  return done.has_value() ? restored : done;
}

Result<void> SoapyDevice::write_gfir_passband() {
  if(!gfir_on) {
    return {};
  }
  for(std::size_t const channel_index : stream_channels()) {
    if(auto const set = sdr->write_setting(soapysdr_rx, channel_index, "ENABLE_GFIR_LPF", std::to_string(bandwidth)); !set.has_value()) {
      return set;
    }
  }
  return {};
}

// Writes the derivation's LO, sample rate and bandwidth to every channel of the stream — the values are shared, one
// derivation feeds them all — and reads them back from its first; the FFT size and the buffers are committed by the
// caller. False with the device's message when a Set fails.
bool SoapyDevice::apply_derivation(Derivation const &derived, std::string &error_message) {
  bool const transmitting = generator != nullptr && generator->is_on();
  if(transmitting) {
    if(auto const why = generator->refusal(derived.rate); why.has_value()) {
      error_message = "the output is on: " + *why;
      return false;
    }
    generator->pause(); // the rate is shared, and SoapyLMS7 restarts every stream on a rate write
  }
  // Resumes on whatever rate the receiver holds now, after a failed Set too.
  auto const resume = [this, transmitting](std::string &message) {
    if(!transmitting) {
      return true;
    }
    auto const resumed = generator->resume(sdr->get_sample_rate(soapysdr_rx, stream_channels().front()));
    if(!resumed.has_value()) {
      message = "the output went off: " + resumed.error().message;
    }
    return resumed.has_value();
  };
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = tune_receiver(channel_index, derived.lo); !set.has_value()) {
      error_message = set.error().message;
      (void)resume(error_message); // NOLINT(bugprone-unused-return-value): the Set failed already
      return false;
    }
    forget_stream_buffer();
    if(auto const set = sdr->set_sample_rate(soapysdr_rx, channel_index, derived.rate); !set.has_value()) {
      error_message = set.error().message;
      (void)resume(error_message); // NOLINT(bugprone-unused-return-value): the Set failed already
      return false;
    }
    if(!bandwidth_range.empty()) {
      if(auto const set = set_receive_bandwidth(channel_index, derived.bandwidth); !set.has_value()) {
        error_message = set.error().message;
        (void)resume(error_message);
        return false;
      }
    }
  }
  frequency = sdr->get_frequency(soapysdr_rx, channels.front());
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channels.front());
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channels.front());
  if(auto const set = write_gfir_passband(); !set.has_value()) {
    error_message = set.error().message;
    (void)resume(error_message); // NOLINT(bugprone-unused-return-value): the Set failed already
    return false;
  }
  return resume(error_message);
}

// The FFT bin indices of one crop: the indices whose centres lie inside [edge_start, edge_stop] for one LO, or the
// single index nearest the start when the window holds no bin centre. The caller guarantees a positive rate and FFT
// size.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the three doubles are the LO and the window's two edges; every call names them
CropIndices SoapyDevice::crop_indices(double lo_hz, double edge_start, double edge_stop) const {
  double const bin_hz = sample_rate / static_cast<double>(fft_size);
  double const lowest_bin_hz = lo_hz - (sample_rate / 2); // the frequency of index 0 after the fft-shift
  double const last_index = static_cast<double>(fft_size) - 1;
  double const wanted_first = std::ceil((edge_start - lowest_bin_hz) / bin_hz);
  double const wanted_last = std::floor((edge_stop - lowest_bin_hz) / bin_hz);
  if(wanted_last >= wanted_first) {
    return {.first = static_cast<std::size_t>(std::clamp(wanted_first, 0.0, last_index)),
            .last = static_cast<std::size_t>(std::clamp(wanted_last, 0.0, last_index))};
  }
  auto const nearest = static_cast<double>(std::lround((edge_start - lowest_bin_hz) / bin_hz));
  auto const index = static_cast<std::size_t>(std::clamp(nearest, 0.0, last_index));
  return {.first = index, .last = index};
}

// The number of bins the current window's trace frame carries before the detector: the crop for one capture, the sum of
// the per-step crops of a stepped sweep.
std::size_t SoapyDevice::frame_bin_count() const {
  if(sample_rate <= 0 || fft_size <= 0) {
    return 0;
  }
  if(span_hz == 0) {
    return zero_span_blocks(); // the zero-span frame's points are the sweep's blocks, one bin level each
  }
  double const start = center_hz - (span_hz / 2);
  double const stop = center_hz + (span_hz / 2);
  if(!stepped) {
    CropIndices const crop = crop_indices(frequency, start, stop);
    return crop.last - crop.first + 1;
  }
  // The stepped sweep's LO placement — the same arithmetic acquire_stepped uses.
  double const enbw = enbw_of(effective_window());
  double const guard = lo_guard_hz + (lo_guard_bins * rbw_target_hz / enbw);
  double const lo_dist = sample_rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
  double const sub_width = (sample_rate * usable_band_fraction / 2) - lo_dist;
  std::size_t const n_steps = sub_width > 0 && span_hz > 0 ? static_cast<std::size_t>(std::ceil(span_hz / sub_width)) : 1;
  auto const freq_bounds = bounds_of(frequency_range);
  std::size_t total = 0;
  for(std::size_t const step : iota(std::size_t{0}, n_steps)) {
    double const sub_start = start + (span_hz * static_cast<double>(step) / static_cast<double>(n_steps));
    double const sub_stop = start + (span_hz * static_cast<double>(step + 1) / static_cast<double>(n_steps));
    double const lo_hz = freq_bounds.has_value() && sub_start - lo_dist >= freq_bounds->min ? sub_start - lo_dist : sub_stop + lo_dist;
    CropIndices const crop = crop_indices(lo_hz, sub_start, sub_stop);
    total += crop.last - crop.first + 1;
  }
  return total;
}

} // namespace rfbench::plugins::soapy
