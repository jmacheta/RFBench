#include "rfbench/transport/contract.hpp"
#include "soapy_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

constexpr double max_sweep_steps = 10'000; // a low fixed rate would step in Hz
constexpr int fft_size_min_exp = 8;
constexpr int fft_size_max_exp = 14;

// Its link sustains 8 MS/s; at the highest rate the driver's buffer overflows between steps and corrupts the blocks.
constexpr double plutosdr_step_rate_hz = 8e6;
// Both channels together. Above it the link drops samples inside the blocks, and a tone smears over the trace.
constexpr double lime_mimo_rate_hz = 30.72e6;

} // namespace

double lo_distance(double rate, double guard) {
  return rate * usable_band_fraction / 2 > near_lo_strip_hz ? std::max(guard, near_lo_strip_hz) : guard;
}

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

bool permits(SoapyRangeList const &ranges, double value) {
  return std::ranges::any_of(ranges, [value](SoapyRange const &range) { return value >= range.min && value <= range.max; });
}

double nearest_permitted(SoapyRangeList const &ranges, double value) {
  double nearest = value;
  double distance = std::numeric_limits<double>::infinity();
  for(SoapyRange const &range : ranges) {
    double const candidate = std::clamp(value, range.min, range.max);
    if(std::abs(candidate - value) < distance) {
      nearest = candidate;
      distance = std::abs(candidate - value);
    }
  }
  return nearest;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the window's edges and the distance; every call names them
std::optional<double> lo_beside(SoapyRangeList const &tuning, double start, double stop, double distance) {
  if(tuning.empty() || permits(tuning, start - distance)) {
    return start - distance;
  }
  return permits(tuning, stop + distance) ? std::optional{stop + distance} : std::nullopt;
}

namespace {

// Beyond the tuning range only what one capture holds is reached: no step can place its LO there. The LO needs its
// distance within the range on one side of the window.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two widths are named at the one call
void narrow_span(Derivation &derived, std::optional<Bounds> const &tuning, double lo_dist, double one_capture) {
  double room = derived.span;
  if(tuning.has_value()) {
    auto const [near, far] = std::minmax({derived.center - tuning->min, tuning->max - derived.center});
    room = 2 * std::min(near, far - lo_dist);
  }
  if(double const widest = std::max({0.0, one_capture, room}); derived.span > widest) {
    derived.span = widest;
    derived.span_coerced = true;
  }
}

// The lowest rate of the ranges at or above the wanted one; 0 when there is none.
double lowest_rate(SoapyRangeList const &ranges, double wanted) {
  double lowest = 0;
  for(SoapyRange const &range : ranges) {
    if(range.max >= wanted && (lowest == 0 || std::max(range.min, wanted) < lowest)) {
      lowest = std::max(range.min, wanted);
    }
  }
  return lowest;
}

} // namespace

// The derivation: the window, the LO outside it, the sample rate that holds the window in the usable band (or the step
// rate when it is wider than one capture), the bandwidth that follows the rate and the FFT size the RBW sets within the
// point cap.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the three doubles are the window's center, span and the requested RBW; every call names them
std::expected<Derivation, std::string> SoapyDevice::derive_window(double center, double span, double rbw) const {
  // The LO's distance counts in the RBW that comes out: with the requested one the read RBW, written back, gives another rate.
  double const enbw = enbw_of(effective_window());
  auto derived = derive_with(center, span, rbw, rbw);
  constexpr int rounds = 6; // each leaves a few percent of the difference
  for(int round = 0; round < rounds && derived.has_value(); ++round) {
    auto const next = derive_with(center, span, rbw, enbw * derived->rate / static_cast<double>(derived->fft_size));
    if(!next.has_value()) {
      break;
    }
    derived = next;
  }
  return derived;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): named at the calls in derive_window
std::expected<Derivation, std::string> SoapyDevice::derive_with(double center, double span, double rbw, double guard_rbw) const {
  Derivation derived;
  derived.center = center;
  derived.span = span;
  double const enbw = enbw_of(effective_window());
  constexpr double smallest_fft = 1U << static_cast<unsigned>(fft_size_min_exp);
  if(auto const rates = bounds_of(sample_rate_range); rates.has_value()) {
    rbw = std::min(rbw, enbw * rates->max / smallest_fft);
  }
  derived.rbw = rbw;
  double const guard = profile.lo_guard_hz + (lo_guard_bins * guard_rbw / enbw);
  // The smallest FFT must still resolve the RBW, so a narrow window with a wide RBW raises the rate.
  double const rbw_rate = smallest_fft * rbw / enbw;
  if(auto const rated = derive_rate(derived, guard, rbw_rate); !rated.has_value()) {
    return std::unexpected{rated.error()};
  }
  if(constexpr double narrowest_span_hz = 1; derived.span > 0 && derived.span < narrowest_span_hz) {
    derived.span = 0; // the edges of a narrower window can be one number
    derived.span_coerced = true;
  }
  if(tracking() && derived.span <= 0) {
    return std::unexpected{span > 0 ? "the sample rate is too low for a tracking sweep" : "tracking needs a frequency span"};
  }
  derive_bandwidth(derived);
  if(auto const placed = derive_lo(derived, guard); !placed.has_value()) {
    return std::unexpected{placed.error()};
  }
  derive_fft_size(derived, enbw, rbw);
  return derived;
}

// The sample rate the window needs: the device's highest rate when the window is wider than one capture — swept in LO
// steps — except the plutosdr (driver key "PlutoSDR"), whose 8 MS/s link cannot drain a 61.44 MS/s capture (measured); else the smallest achievable
// rate at or above f_min, which holds the window and lets the smallest FFT resolve the RBW, so a rate inside a range gap moves to the next range
// above it. With the rate's auto off, the fixed rate is written whatever the span and the window never steps: a span wider than the usable band holds
// is coerced to one capture around the same center. An error when no range holds the window.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the guard and the RBW rate are named at the one call
std::expected<void, std::string> SoapyDevice::derive_rate(Derivation &derived, double guard, double rbw_rate) const {
  auto const narrow_to_reach = [&](double one_capture) {
    narrow_span(derived, bounds_of(frequency_range), std::max(guard, near_lo_strip_hz), one_capture);
  };
  auto const step_width = [&] { return (derived.rate * usable_band_fraction / 2) - lo_distance(derived.rate, guard); };
  auto rate_bounds = bounds_of(sample_rate_range);
  if(rate_bounds.has_value() && rate_limited_by_output()) {
    rate_bounds->max = std::min(rate_bounds->max, plutosdr_tx_rate_hz);
  }
  if(!sample_rate_auto) {
    return derive_fixed_rate(derived, guard, rate_bounds);
  }
  if(rate_bounds.has_value() && profile.auto_rate_hz < rate_bounds->max) {
    rate_bounds->max = nearest_permitted(sample_rate_range, profile.auto_rate_hz);
  }
  if(mimo && rate_bounds.has_value()) {
    rate_bounds->max = std::min(rate_bounds->max, driver == "lime" ? lime_mimo_rate_hz : plutosdr_step_rate_hz);
  }
  if(tracking() && rate_bounds.has_value()) {
    derived.stepped = true;
    derived.rate = nearest_permitted(sample_rate_range, std::min(rate_bounds->max, tracking_rate_hz));
    narrow_to_reach(step_width());
    return {};
  }
  double const one_capture = rate_bounds.has_value() ? std::max(0.0, (rate_bounds->max * usable_band_fraction / 2) - guard) : derived.span;
  narrow_to_reach(one_capture);
  if(rate_bounds.has_value() && derived.span > one_capture) {
    derived.stepped = true;
    derived.rate = rate_bounds->max;
    if(driver_key == "PlutoSDR") {
      derived.rate = std::min(derived.rate, plutosdr_step_rate_hz);
    }
    return {};
  }
  double const floor = lowest_rate_for(derived.center - (derived.span / 2), guard);
  // a wider RBW is coerced on the plutosdr: its link sustains no more
  double const rbw_floor = driver_key == "PlutoSDR" ? std::min(rbw_rate, plutosdr_step_rate_hz) : rbw_rate;
  double const f_min = std::max({2 * (derived.span + guard) / usable_band_fraction, rbw_floor, floor});
  if(!rate_bounds.has_value()) {
    derived.rate = f_min;
    return {};
  }
  derived.rate = lowest_rate(sample_rate_range, std::min(f_min, rate_bounds->max));
  if(derived.rate == 0) { // the device reports no usable range
    return std::unexpected{"the window needs a sample rate above the device's range"};
  }
  return {};
}

std::expected<void, std::string> SoapyDevice::derive_fixed_rate(Derivation &derived, double guard, std::optional<Bounds> const &rates) const {
  auto const at_rate = [&](double wanted) -> std::expected<void, std::string> {
    derived.rate = nearest_permitted(sample_rate_range, rates.has_value() ? std::min(wanted, rates->max) : wanted);
    if(derived.rate <= 0) {
      return std::unexpected{"the fixed sample rate is not usable"};
    }
    derived.stepped = tracking(); // a tracking sweep steps at any rate
    double widest = std::max(0.0, (derived.rate * usable_band_fraction / 2) - guard);
    if(derived.stepped) {
      double const step_width = (derived.rate * usable_band_fraction / 2) - lo_distance(derived.rate, guard);
      narrow_span(derived, bounds_of(frequency_range), std::max(guard, near_lo_strip_hz), step_width);
      widest = max_sweep_steps * std::max(0.0, step_width);
    }
    if(derived.span > widest) {
      derived.span = widest;
      derived.span_coerced = true;
    }
    return {};
  };
  Derivation const asked = derived;
  if(auto const fitted = at_rate(fixed_sample_rate); !fitted.has_value()) {
    return fitted;
  }
  // The floor is that of the window the fixed rate leaves.
  if(double const floor = lowest_rate_for(derived.center - (derived.span / 2), guard); floor > derived.rate) {
    derived = asked;
    return at_rate(floor);
  }
  return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): named at the one call
double SoapyDevice::lowest_rate_for(double window_start, double guard) const {
  // The LO stands a guard below the window; the wider near-LO strip is only taken at rates far above this floor.
  bool const mixing = window_start - guard < lime_lo_min_hz;
  return driver == "lime" && (mixing || output_runs()) ? lime_mixing_rate_hz : 0;
}

// The smallest bandwidth at or above the rate, else the highest; with auto off, the one the user set.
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

// An error when the LO fits the range neither below nor above the window. A stepped window gives the first step's LO.
std::expected<void, std::string> SoapyDevice::derive_lo(Derivation &derived, double guard) const {
  double const start = derived.center - (derived.span / 2);
  double const lo_dist = derived.stepped ? lo_distance(derived.rate, guard) : guard;
  double const step_width = (derived.rate * usable_band_fraction / 2) - lo_dist;
  auto const steps = derived.stepped && step_width > 0 ? static_cast<std::size_t>(std::ceil(derived.span / step_width)) : std::size_t{1};
  for(std::size_t const step : iota(std::size_t{0}, std::max(steps, std::size_t{1}))) {
    double const width = derived.span / static_cast<double>(std::max(steps, std::size_t{1}));
    double const step_start = start + (width * static_cast<double>(step));
    auto const beside = lo_beside(frequency_range, step_start, step_start + width, lo_dist);
    if(!beside.has_value()) {
      return std::unexpected{"the SDR cannot place its LO around the window"};
    }
    if(step == 0) {
      derived.lo = *beside;
    }
  }
  return {};
}

// The power of two closest to ENBW * rate / rbw on a log scale; an RBW that would give more than max_trace_points is coerced up.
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

// One the device cannot tune gets the next wider one. The LMS7002M fails now and then to lock the clock it tunes the filter
// with between 30 and 34 MHz.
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
  auto const tune = [&] { return sdr->set_frequency(soapysdr_rx, channel_index, lo_hz); };
  bool const filter_moves = driver == "lime" && std::min(lo_hz, sdr->get_frequency(soapysdr_rx, channel_index)) < lime_lo_min_hz;
  auto done = filter_moves ? with_filter_gain(channel_index, tune) : tune();
  if(done.has_value()) {
    tuned_lo_hz = lo_hz;
  }
  return done;
}

// LimeSuite tunes the filter for the TIA gain in force and leaves it there: tuned with the TIA at its lowest, the levels at
// higher gains read about 2 dB low. So it is tuned with the TIA at the top.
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

Result<void> SoapyDevice::apply_derivation(Derivation const &derived) {
  bool const transmitting = generator != nullptr && generator->is_on();
  if(transmitting) {
    if(auto const why = generator->refusal(derived.rate); why.has_value()) {
      return std::unexpected{Error{.code = Code::device_error, .message = "the output is on: " + *why, .id = ""}};
    }
    generator->pause(); // the rate is shared, and SoapyLMS7 restarts every stream on a rate write
  }
  auto const written = write_derivation(derived);
  // Resumes on whatever rate the receiver holds now, after a failed Set too.
  if(transmitting) {
    if(auto const resumed = generator->resume(sdr->get_sample_rate(soapysdr_rx, stream_channels().front())); !resumed.has_value()) {
      return std::unexpected{Error{.code = Code::device_error, .message = "the output went off: " + resumed.error().message, .id = ""}};
    }
  }
  return written;
}

// Reads the values back from the stream's first channel. The caller commits the FFT size and the buffers.
Result<void> SoapyDevice::write_derivation(Derivation const &derived) {
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = tune_receiver(channel_index, derived.lo); !set.has_value()) {
      return set;
    }
    forget_stream_buffer();
    if(auto const set = sdr->set_sample_rate(soapysdr_rx, channel_index, derived.rate); !set.has_value()) {
      return set;
    }
    if(!bandwidth_range.empty()) {
      if(auto const set = set_receive_bandwidth(channel_index, derived.bandwidth); !set.has_value()) {
        return set;
      }
    }
  }
  frequency = sdr->get_frequency(soapysdr_rx, channels.front());
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channels.front());
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channels.front());
  return write_gfir_passband();
}

// The FFT bin indices of one crop: the indices whose centres lie inside [edge_start, edge_stop] for one LO, or the
// single index nearest the start when the window holds no bin centre.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the three doubles are the LO and the window's two edges; every call names them
CropIndices SoapyDevice::crop_indices(double lo_hz, double edge_start, double edge_stop) const {
  double const bin_hz = sample_rate / static_cast<double>(fft_size);
  double const lowest_bin_hz = lo_hz - (sample_rate / 2);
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

// Before the detector.
std::size_t SoapyDevice::frame_bin_count() const {
  if(sample_rate <= 0 || fft_size <= 0) {
    return 0;
  }
  if(span_hz == 0) {
    return zero_span_blocks(); // one bin level per block
  }
  if(!stepped) {
    CropIndices const crop = crop_indices(frequency, center_hz - (span_hz / 2), center_hz + (span_hz / 2));
    return crop.last - crop.first + 1;
  }
  SweepPlan const plan = sweep_plan();
  std::size_t total = 0;
  for(std::size_t const step : iota(std::size_t{0}, plan.n_steps)) {
    SweepStep const here = step_of(plan, step);
    CropIndices const crop = crop_indices(here.lo, here.start, here.stop);
    total += crop.last - crop.first + 1;
  }
  return total;
}

} // namespace rfbench::plugins::soapy
