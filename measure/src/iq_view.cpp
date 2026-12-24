// The views of an IQ stream over time: mix to the offset, filter and decimate, then reduce a capture to the envelopes of
// I, Q, amplitude, frequency and phase and to the points of the constellation.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/iq_view.hpp"

#include "iq_demod.hpp"
#include "iq_run.hpp"
#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr double default_span = 5e-3; // s
constexpr double max_span = 10;       // s
constexpr std::size_t min_outputs = 16;
constexpr double min_bandwidth_of_rate = 1e-3;
constexpr double max_bandwidth_of_rate = 0.8; // above it the transition to the Nyquist frequency gets too steep
constexpr double updates_per_second = 30;
constexpr std::size_t max_time_points = 2000;
constexpr std::size_t max_constellation_points = 4096;
constexpr std::size_t max_audio_points = 8192;
constexpr std::size_t chunk = 4096;        // input samples mixed at a time
constexpr std::size_t lanes = 8;           // partial sums of the filter, so it vectorizes
constexpr double stop_band_db = 60;        // of the channel filter
constexpr double kaiser_slope = 2.285;     // of Kaiser's estimate of the filter length
constexpr double volts_to_dbm_offset = 10; // a complex amplitude A in V at 50 ohm: |A|^2 / 100 W = 20 log10 A + 10 dBm
constexpr float amplitude_floor = 1e-15F;  // -300 dB
constexpr std::string_view time_suffix = ".time";
constexpr std::string_view constellation_suffix = ".constellation";
constexpr std::string_view demod_suffix = ".demod";
constexpr std::string_view audio_suffix = ".audio";
constexpr std::array<std::string_view, demod_ids.size()> demod_units = {"", "%", "Hz", "rad"}; // of the demodulated signal
// ponytail: the demodulation holds the whole capture and fits it in one pass, so a demodulated capture is bounded
constexpr std::size_t max_demod_outputs = 1U << 21U;

// The quantities of the time frame that have an envelope; the level is the amplitude's in dB.
constexpr std::size_t in_phase = 0;
constexpr std::size_t quadrature = 1;
constexpr std::size_t amplitude = 2;
constexpr std::size_t frequency = 3;
constexpr std::size_t phase = 4;
constexpr std::size_t quantity_count = 5;

// The angle of (real, imaginary) in radians, within 2e-5; without branches, so a loop over it vectorizes.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order of atan2
inline float angle_of(float imaginary, float real) {
  float const magnitude_x = std::abs(real);
  float const magnitude_y = std::abs(imaginary);
  float const larger = std::max(magnitude_x, magnitude_y);
  float const ratio = std::min(magnitude_x, magnitude_y) / (larger > 0 ? larger : 1.0F);
  float const square = ratio * ratio;
  // NOLINTBEGIN(readability-magic-numbers): the coefficients of the arctangent's polynomial
  float angle =
      ratio * (0.99997726F +
               (square * (-0.33262347F + (square * (0.19354346F + (square * (-0.11643287F + (square * (0.05265332F - (square * 0.01172120F))))))))));
  // NOLINTEND(readability-magic-numbers)
  angle = magnitude_y > magnitude_x ? (std::numbers::pi_v<float> / 2) - angle : angle;
  angle = real < 0 ? std::numbers::pi_v<float> - angle : angle;
  return std::copysign(angle, imaginary);
}

// The low-pass of the channel filter: a Kaiser-windowed sinc with unit gain at 0 Hz, padded to a multiple of `lanes`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the pass edge, then the stop edge, as fractions of the rate
std::vector<float> low_pass(double pass, double stop) {
  double const cutoff = (pass + stop) / 2;
  auto count = static_cast<std::size_t>(std::ceil((stop_band_db - 8) / (kaiser_slope * 2 * std::numbers::pi * (stop - pass)))) + 1;
  count |= 1U; // odd: the delay is a whole sample
  double const beta = 0.1102 * (stop_band_db - 8.7);
  double const middle = static_cast<double>(count - 1) / 2;
  std::vector<double> taps(count);
  double sum = 0;
  for(auto [index, tap] : enumerate(taps)) {
    double const from_middle = static_cast<double>(index) - middle;
    double const argument = 2 * std::numbers::pi * cutoff * from_middle;
    double const sinc = from_middle == 0 ? 2 * cutoff : std::sin(argument) / (std::numbers::pi * from_middle);
    double const edge = from_middle / middle;
    tap = sinc * std::cyl_bessel_i(0.0, beta * std::sqrt(std::max(0.0, 1 - (edge * edge))));
    sum += tap;
  }
  std::vector<float> result((count + lanes - 1) / lanes * lanes, 0.0F);
  for(auto [index, tap] : enumerate(taps)) {
    result[static_cast<std::size_t>(index)] = static_cast<float>(tap / sum);
  }
  return result;
}

// The filter at one output: the sum over `count` taps, a multiple of `lanes`. Partial sums named one by one let the
// additions overlap.
// NOLINTBEGIN(readability-identifier-length, readability-magic-numbers): the eight partial sums and their places
inline float dot(float const *taps, float const *values, std::size_t count) {
  float s0 = 0;
  float s1 = 0;
  float s2 = 0;
  float s3 = 0;
  float s4 = 0;
  float s5 = 0;
  float s6 = 0;
  float s7 = 0;
  for(std::size_t first = 0; first < count; first += lanes) {
    s0 += taps[first] * values[first];
    s1 += taps[first + 1] * values[first + 1];
    s2 += taps[first + 2] * values[first + 2];
    s3 += taps[first + 3] * values[first + 3];
    s4 += taps[first + 4] * values[first + 4];
    s5 += taps[first + 5] * values[first + 5];
    s6 += taps[first + 6] * values[first + 6];
    s7 += taps[first + 7] * values[first + 7];
  }
  return ((s0 + s4) + (s1 + s5)) + ((s2 + s6) + (s3 + s7));
}
// NOLINTEND(readability-identifier-length, readability-magic-numbers)

// The filter without decimation over all outputs, out[n] = sum taps[k] values[n + k]. The taps are symmetric about
// their largest, so two samples share each product; the loops over the outputs vectorize.
void filter_every_sample(std::vector<float> const &taps, float const *values, std::vector<float> &out) {
  auto const middle = static_cast<std::size_t>(std::ranges::max_element(taps) - taps.begin());
  float *const sums = out.data();
  std::size_t const count = out.size();
  float const centre = taps[middle];
  for(std::size_t at = 0; at < count; ++at) {
    sums[at] = centre * values[at + middle];
  }
  std::size_t first = 0;
  for(; first + 1 < middle; first += 2) { // two pairs a pass
    float const *const low = values + first;
    float const *const high = values + (2 * middle) - first - 1;
    float const outer = taps[first];
    float const inner = taps[first + 1];
    for(std::size_t at = 0; at < count; ++at) {
      sums[at] += (outer * (low[at] + high[at + 1])) + (inner * (low[at + 1] + high[at]));
    }
  }
  if(first < middle) {
    float const *const low = values + first;
    float const *const high = values + (2 * middle) - first;
    for(std::size_t at = 0; at < count; ++at) {
      sums[at] += taps[first] * (low[at] + high[at]);
    }
  }
}

// The smallest and largest value of each bucket of one quantity, and where in the capture each came.
struct Envelope {
  struct Bucket {
    float low = std::numeric_limits<float>::max();
    float high = std::numeric_limits<float>::lowest();
    std::uint32_t low_at = 0;
    std::uint32_t high_at = 0;
  };
  std::vector<Bucket> buckets;

  // Takes the values from the capture's output `first` on, all of them in bucket `index`.
  void add(std::size_t index, float const *values, std::size_t count, std::uint32_t first) {
    Bucket &bucket = buckets[index];
    float low = bucket.low;
    float high = bucket.high;
    for(std::size_t at = 0; at < count; ++at) {
      low = values[at] < low ? values[at] : low;
      high = values[at] > high ? values[at] : high;
    }
    if(low < bucket.low) {
      bucket.low = low;
      bucket.low_at = first + static_cast<std::uint32_t>(std::find(values, values + count, low) - values);
    }
    if(high > bucket.high) {
      bucket.high = high;
      bucket.high_at = first + static_cast<std::uint32_t>(std::find(values, values + count, high) - values);
    }
  }

  // The points of the trace: each bucket's two extremes in the order they came, or its one value.
  [[nodiscard]] std::vector<float> points(bool pairs) const {
    std::vector<float> result;
    result.reserve(buckets.size() * (pairs ? 2 : 1));
    for(Bucket const &bucket : buckets) {
      if(!pairs) {
        result.push_back(bucket.low);
        continue;
      }
      bool const low_first = bucket.low_at <= bucket.high_at;
      result.push_back(low_first ? bucket.low : bucket.high);
      result.push_back(low_first ? bucket.high : bucket.low);
    }
    return result;
  }
};

} // namespace

void add_iq_view_streams(device::Schema &schema) {
  if(device::find_tagged(schema.parameters, "iq.center") == nullptr || device::find_tagged(schema.parameters, "iq.sample_rate") == nullptr) {
    return;
  }
  std::vector<device::Stream> computed;
  for(auto const &stream : schema.streams) {
    if(stream.kind != device::StreamKind::iq) {
      continue;
    }
    std::string const label = stream.label.empty() ? stream.id : stream.label;
    device::Stream time = stream;
    time.id += time_suffix;
    time.label = label + " over time";
    time.kind = device::StreamKind::trace;
    time.source = stream.id;
    time.channels = {"i", "q", "amplitude", "level", "frequency", "phase"};
    time.channel_labels.clear();
    device::Stream constellation = time;
    constellation.id = stream.id + std::string{constellation_suffix};
    constellation.label = label + " constellation";
    constellation.channels = {"iq"};
    device::Stream demod = time;
    demod.id = stream.id + std::string{demod_suffix};
    demod.label = label + " demodulated";
    demod.channels = {"demod"};
    device::Stream audio = demod;
    audio.id = stream.id + std::string{audio_suffix};
    audio.label = label + " audio spectrum";
    computed.push_back(std::move(time));
    computed.push_back(std::move(constellation));
    computed.push_back(std::move(demod));
    computed.push_back(std::move(audio));
  }
  std::ranges::move(computed, std::back_inserter(schema.streams));
}

struct IqView::State {
  IqViewSpec spec;
  IqRun input;
  bool with_demod = true; // the last add's `demodulate`

  // The capture plan of the sample rate.
  double bandwidth = 0;       // the effective one; the rate without a filter
  double offset = 0;          // the effective one
  std::size_t decimation = 1; // input samples per output
  std::size_t outputs = 0;    // points of one capture
  std::size_t need = 0;       // input samples of one capture
  std::size_t period = 0;     // input samples from one capture to the next
  std::size_t buckets = 0;
  std::size_t constellation_count = 0;
  std::vector<float> taps; // empty without a filter
  std::vector<float> turn_re;
  std::vector<float> turn_im; // the mixer over one chunk

  // The running capture.
  std::uint64_t position = 0; // input samples since the last restart: the mixer's phase
  std::size_t into = 0;       // input samples into the period
  std::vector<float> line_re;
  std::vector<float> line_im; // mixed samples the filter has not passed yet
  std::size_t line_start = 0; // the next output's first sample in the line
  std::size_t made = 0;       // outputs so far, the one before the first point included
  float last_angle = 0;
  double unwrapped = 0; // degrees
  std::array<Envelope, quantity_count> envelopes;
  std::vector<std::complex<float>> constellation;
  std::vector<std::complex<float>> demod_samples; // the whole capture, only with a demodulation
  bool overload = false;
  bool uncalibrated = false;
  bool lost = false; // the next frame says gap
  std::chrono::system_clock::time_point started;
  std::uint64_t emitted = 0;

  // Scratch of one chunk.
  std::vector<float> out_re;
  std::vector<float> out_im;
  std::vector<float> magnitudes;
  std::vector<float> steps;  // the phase step from the output before, then the frequency
  std::vector<float> angles; // wrapped, then the unwrapped phase in degrees

  void clear_capture() {
    line_re.clear();
    line_im.clear();
    line_start = 0;
    made = 0;
    for(Envelope &envelope : envelopes) {
      envelope.buckets.assign(buckets, {});
    }
    constellation.clear();
    demod_samples.clear();
    overload = false;
    uncalibrated = false;
  }

  void clear() {
    position = 0;
    into = 0;
    clear_capture();
  }

  // The longest capture at the output rate.
  [[nodiscard]] double longest() const {
    double const out_rate = input.rate / static_cast<double>(decimation);
    return spec.demod == Demod::off ? max_span : std::min(max_span, static_cast<double>(max_demod_outputs) / out_rate);
  }

  void build() {
    double const rate = input.rate;
    offset = std::clamp(spec.offset, -rate / 2, rate / 2);
    taps.clear();
    decimation = 1;
    bandwidth = rate;
    if(spec.bandwidth > 0) {
      bandwidth = std::clamp(spec.bandwidth, rate * min_bandwidth_of_rate, rate * max_bandwidth_of_rate);
      // The output rate is at least twice the bandwidth, so the transition is wide and the filter short.
      decimation = std::max(std::size_t{1}, static_cast<std::size_t>(rate / (2 * bandwidth)));
      double const pass = bandwidth / 2 / rate;
      double const stop = decimation > 1 ? (1.0 / static_cast<double>(decimation)) - pass : std::min(2 * pass, 0.5);
      taps = low_pass(pass, stop);
    }
    double const out_rate = rate / static_cast<double>(decimation);
    double const span = spec.span > 0 ? spec.span : default_span;
    outputs = static_cast<std::size_t>(std::llround(std::clamp(span, static_cast<double>(min_outputs) / out_rate, longest()) * out_rate));
    outputs = std::max(outputs, min_outputs);
    // One output more than points: the first point's frequency is the step from the output before it.
    need = (outputs * decimation) + std::max(taps.size(), std::size_t{1});
    period = std::max(need, static_cast<std::size_t>(rate / updates_per_second));
    buckets = outputs > max_time_points ? max_time_points / 2 : outputs;
    constellation_count = std::min(outputs, max_constellation_points);
    turn_re.resize(chunk);
    turn_im.resize(chunk);
    for(std::size_t const index : iota(std::size_t{0}, chunk)) {
      double const angle = -2 * std::numbers::pi * std::fmod(offset / rate * static_cast<double>(index), 1.0);
      turn_re[index] = static_cast<float>(std::cos(angle));
      turn_im[index] = static_cast<float>(std::sin(angle));
    }
    clear();
  }

  // Appends `count` samples, at most a chunk, mixed down by the offset.
  void mix(std::complex<float> const *samples, std::size_t count) {
    std::size_t const held = line_re.size();
    line_re.resize(held + count);
    line_im.resize(held + count);
    float *const mixed_re = line_re.data() + held;
    float *const mixed_im = line_im.data() + held;
    if(offset == 0) {
      for(std::size_t index = 0; index < count; ++index) {
        mixed_re[index] = samples[index].real();
        mixed_im[index] = samples[index].imag();
      }
      return;
    }
    double const angle = -2 * std::numbers::pi * std::fmod(offset / input.rate * static_cast<double>(position), 1.0);
    auto const start_re = static_cast<float>(std::cos(angle));
    auto const start_im = static_cast<float>(std::sin(angle));
    for(std::size_t index = 0; index < count; ++index) {
      float const rotate_re = (turn_re[index] * start_re) - (turn_im[index] * start_im);
      float const rotate_im = (turn_re[index] * start_im) + (turn_im[index] * start_re);
      mixed_re[index] = (samples[index].real() * rotate_re) - (samples[index].imag() * rotate_im);
      mixed_im[index] = (samples[index].real() * rotate_im) + (samples[index].imag() * rotate_re);
    }
  }

  // The outputs the line now holds enough samples for, into out_re and out_im.
  void filter() {
    out_re.clear();
    out_im.clear();
    std::size_t const length = std::max(taps.size(), std::size_t{1});
    if(line_start + length > line_re.size()) {
    } else if(decimation == 1) {
      std::size_t const count = line_re.size() - line_start - length + 1;
      out_re.resize(count);
      out_im.resize(count);
      if(taps.empty()) {
        std::copy_n(line_re.data() + line_start, count, out_re.data());
        std::copy_n(line_im.data() + line_start, count, out_im.data());
      } else {
        filter_every_sample(taps, line_re.data() + line_start, out_re);
        filter_every_sample(taps, line_im.data() + line_start, out_im);
      }
      line_start += count;
    } else {
      for(; line_start + length <= line_re.size(); line_start += decimation) {
        out_re.push_back(dot(taps.data(), line_re.data() + line_start, length));
        out_im.push_back(dot(taps.data(), line_im.data() + line_start, length));
      }
    }
    std::size_t const passed = std::min(line_start, line_re.size());
    line_re.erase(line_re.begin(), line_re.begin() + static_cast<std::ptrdiff_t>(passed));
    line_im.erase(line_im.begin(), line_im.begin() + static_cast<std::ptrdiff_t>(passed));
    line_start -= passed;
  }

  // Adds the new outputs to the envelopes and the constellation.
  void reduce() {
    std::size_t count = out_re.size();
    if(count == 0) {
      return;
    }
    magnitudes.resize(count);
    steps.resize(count);
    angles.resize(count);
    float const *const filtered_re = out_re.data();
    float const *const filtered_im = out_im.data();
    float *const magnitude = magnitudes.data();
    float *const angle = angles.data();
    for(std::size_t index = 0; index < count; ++index) {
      magnitude[index] = std::sqrt((filtered_re[index] * filtered_re[index]) + (filtered_im[index] * filtered_im[index]));
      angle[index] = angle_of(filtered_im[index], filtered_re[index]);
    }
    if(spec.demod != Demod::off) {
      // one more than the capture's points: the one before the first
      for(std::size_t index = 0; index < count && demod_samples.size() <= outputs; ++index) {
        demod_samples.emplace_back(filtered_re[index], filtered_im[index]);
      }
    }
    std::size_t skip = 0;
    if(made == 0) { // the output before the first point: only its angle is used
      last_angle = angle[0];
      skip = 1;
    }
    // The phase step from the output before, into the frequency channel.
    float *const step = steps.data();
    for(std::size_t index = skip; index < count; ++index) {
      float turned = angle[index] - (index == 0 ? last_angle : angle[index - 1]);
      turned -= turned > std::numbers::pi_v<float> ? 2 * std::numbers::pi_v<float> : 0.0F;
      turned += turned < -std::numbers::pi_v<float> ? 2 * std::numbers::pi_v<float> : 0.0F;
      step[index] = turned;
    }
    last_angle = angle[count - 1];
    constexpr double degrees = 180 / std::numbers::pi;
    for(std::size_t index = skip; index < count; ++index) {
      unwrapped = made + index == 1 ? angle[index] * degrees : unwrapped + (step[index] * degrees);
      angle[index] = static_cast<float>(unwrapped);
    }
    auto const hertz = static_cast<float>(input.rate / static_cast<double>(decimation) / (2 * std::numbers::pi));
    for(std::size_t index = skip; index < count; ++index) {
      step[index] *= hertz;
    }
    std::array<float const *, quantity_count> const series{filtered_re, filtered_im, magnitude, step, angle};
    std::size_t const first_point = made + skip - 1;
    made += count;
    count -= skip;
    for(std::size_t done = 0; done < count;) {
      std::size_t const point = first_point + done;
      std::size_t const bucket = point * buckets / outputs;
      std::size_t const bucket_end = (((bucket + 1) * outputs) + buckets - 1) / buckets;
      std::size_t const take = std::min(count - done, bucket_end - point);
      for(auto [quantity, envelope] : enumerate(envelopes)) {
        envelope.add(bucket, series[static_cast<std::size_t>(quantity)] + skip + done, take, static_cast<std::uint32_t>(point));
      }
      done += take;
    }
    // the constellation: points evenly spread over the capture
    for(;;) {
      std::size_t const wanted = constellation.size() * outputs / constellation_count;
      if(constellation.size() == constellation_count || wanted >= first_point + count) {
        break;
      }
      std::size_t const from = skip + wanted - first_point;
      constellation.emplace_back(filtered_re[from], filtered_im[from]);
    }
  }

  // The frame of one computed stream of the finished capture, without its channels.
  [[nodiscard]] std::shared_ptr<device::Frame> frame_of(device::Frame const &block, device::Schema const &schema, std::string_view suffix,
                                                        std::size_t points, double stop) const {
    auto frame = std::make_shared<device::Frame>();
    frame->stream = block.stream + std::string{suffix};
    frame->sequence = emitted;
    frame->settings_sequence = input.settings_sequence;
    frame->time_start = started;
    frame->time = started + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                std::chrono::duration<double>(static_cast<double>(need) / input.rate));
    frame->x = device::Axis{.points = device::Grid{.start = 0, .stop = stop, .count = static_cast<std::uint32_t>(points)}, .unit = "s"};
    frame->gap = lost;
    frame->overload = overload;
    frame->uncalibrated = uncalibrated;
    for(auto const &entry : block.provenance) {
      if(!of_the_device_trace(schema, entry.first)) {
        frame->provenance.push_back(entry);
      }
    }
    double const rate = input.rate;
    double const out_rate = rate / static_cast<double>(decimation);
    frame->provenance.emplace_back("iqv.span", static_cast<double>(outputs) / out_rate);
    frame->provenance.emplace_back("iqv.offset", offset);
    frame->provenance.emplace_back("iqv.bandwidth", bandwidth);
    frame->provenance.emplace_back("iqv.rate", out_rate);
    frame->provenance.emplace_back("iqv.samples", static_cast<std::int64_t>(outputs));
    // What the settings may be at this sample rate.
    frame->info.emplace_back("iqv.span_min", static_cast<double>(min_outputs) / out_rate);
    frame->info.emplace_back("iqv.span_max", longest());
    frame->info.emplace_back("iqv.offset_max", rate / 2);
    frame->info.emplace_back("iqv.bandwidth_min", rate * min_bandwidth_of_rate);
    frame->info.emplace_back("iqv.bandwidth_max", rate * max_bandwidth_of_rate);
    return frame;
  }

  // The channel the spec names, else the block's first.
  [[nodiscard]] device::Channel const &channel_of(device::Frame const &block) const {
    auto const found = std::ranges::find(block.channels, spec.source, &device::Channel::id);
    return found == block.channels.end() ? block.channels.front() : *found;
  }

  void finish(device::Frame const &block, device::Schema const &schema, std::vector<std::shared_ptr<device::Frame const>> &out) {
    ++emitted;
    auto const &source = channel_of(block);
    bool const volts = source.unit == "V";
    std::string const linear = source.unit.empty() ? std::string{"FS"} : source.unit;
    bool const pairs = buckets != outputs;
    std::size_t const points = pairs ? buckets * 2 : buckets;
    double const span = static_cast<double>(outputs) * static_cast<double>(decimation) / input.rate;
    auto time = frame_of(block, schema, time_suffix, points, span * static_cast<double>(points - 1) / static_cast<double>(points));
    auto const add = [&](char const *id, std::string unit, std::vector<float> data) {
      time->channels.push_back(device::Channel{.id = id, .unit = std::move(unit), .data = std::move(data)});
    };
    auto magnitude = envelopes[amplitude].points(pairs);
    std::vector<float> level(magnitude.size());
    float const dbm = volts ? static_cast<float>(volts_to_dbm_offset) : 0.0F;
    std::ranges::transform(magnitude, level.begin(), [dbm](float value) { return (20 * std::log10(std::max(value, amplitude_floor))) + dbm; });
    add("i", linear, envelopes[in_phase].points(pairs));
    add("q", linear, envelopes[quadrature].points(pairs));
    add("amplitude", linear, std::move(magnitude));
    add("level", volts ? "dBm" : "dBFS", std::move(level));
    add("frequency", "Hz", envelopes[frequency].points(pairs));
    add("phase", "deg", envelopes[phase].points(pairs));
    out.push_back(std::move(time));
    auto cloud = frame_of(block, schema, constellation_suffix, constellation_count,
                          span * static_cast<double>(constellation_count - 1) / static_cast<double>(constellation_count));
    cloud->channels.push_back(device::Channel{.id = "iq", .unit = linear, .data = constellation});
    out.push_back(std::move(cloud));
    if(spec.demod != Demod::off && with_demod) {
      finish_demod(block, schema, out, volts, span);
    }
    lost = false;
  }

  // The demodulated signal and its spectrum, with their numbers in both frames' `info`.
  void finish_demod(device::Frame const &block, device::Schema const &schema, std::vector<std::shared_ptr<device::Frame const>> &out, bool volts,
                    double span) const {
    auto const result = demodulate(demod_samples, input.rate / static_cast<double>(decimation), spec, bandwidth, volts);
    std::string const unit{demod_units[static_cast<std::size_t>(spec.demod)]};
    Envelope envelope;
    envelope.buckets.assign(buckets, {});
    for(std::size_t done = 0; done < result.signal.size();) {
      std::size_t const bucket = done * buckets / outputs;
      std::size_t const take = std::min(result.signal.size() - done, ((((bucket + 1) * outputs) + buckets - 1) / buckets) - done);
      envelope.add(bucket, result.signal.data() + done, take, static_cast<std::uint32_t>(done));
      done += take;
    }
    bool const pairs = buckets != outputs;
    std::size_t const points = pairs ? buckets * 2 : buckets;
    auto time = frame_of(block, schema, demod_suffix, points, span * static_cast<double>(points - 1) / static_cast<double>(points));
    time->channels.push_back(device::Channel{.id = "demod", .unit = unit, .data = envelope.points(pairs)});

    // The spectrum with at most max_audio_points points: the largest bin of each.
    std::size_t const bins = result.spectrum.size();
    std::size_t const size = std::min(bins, max_audio_points);
    std::vector<float> levels(size, std::numeric_limits<float>::lowest());
    for(std::size_t bin = 0; bin < bins; ++bin) {
      float &level = levels[bin * size / bins];
      level = std::max(level, result.spectrum[bin]);
    }
    // a point stands in the middle of its bins
    double const top = static_cast<double>(bins - 1) * result.spectrum_step;
    double const half = (static_cast<double>(bins) / static_cast<double>(size) - 1) / 2 * result.spectrum_step;
    auto audio = frame_of(block, schema, audio_suffix, size, 0);
    audio->x = device::Axis{.points = device::Grid{.start = half, .stop = top - half, .count = static_cast<std::uint32_t>(size)}, .unit = "Hz"};
    audio->channels.push_back(device::Channel{.id = "demod", .unit = "dB" + unit, .data = std::move(levels)});

    for(auto const &frame : {time, audio}) {
      frame->provenance.emplace_back("iqv.demod", std::string{demod_ids[static_cast<std::size_t>(spec.demod)]});
      frame->provenance.emplace_back("iqv.low_pass", spec.low_pass);
      frame->provenance.emplace_back("iqv.high_pass", spec.high_pass);
      frame->provenance.emplace_back("iqv.deemphasis", spec.demod == Demod::fm ? spec.deemphasis : 0.0);
      for(auto [index, value] : enumerate(result.numbers)) {
        if(value.has_value()) {
          frame->info.emplace_back("demod." + std::string{demod_result_ids[static_cast<std::size_t>(index)]}, *value);
        }
      }
      frame->info.emplace_back("demod.power_unit", std::string{volts ? "dBm" : "dBFS"});
      std::string warning = result.warning;
      if(overload) {
        warning += (warning.empty() ? "" : "; ") + std::string{"overload"};
      }
      if(!warning.empty()) {
        frame->info.emplace_back("demod.warning", std::move(warning));
      }
    }
    out.push_back(std::move(time));
    out.push_back(std::move(audio));
  }
};

IqView::IqView(IqViewSpec spec) : state(std::make_unique<State>()) { state->spec = std::move(spec); }
IqView::IqView(IqView &&) noexcept = default;
IqView &IqView::operator=(IqView &&) noexcept = default;
IqView::~IqView() = default;

void IqView::drop() {
  state->lost = true;
  state->clear();
}

std::vector<std::shared_ptr<device::Frame const>> IqView::add(device::Frame const &block, device::Schema const &schema, bool demodulate) {
  auto &run = *state;
  run.with_demod = demodulate;
  auto const step = run.input.take(block, schema);
  if(step == IqRun::Step::unusable) {
    return {};
  }
  if(step == IqRun::Step::rebuild) {
    run.build();
  } else if(step == IqRun::Step::restart) {
    run.clear();
  }
  run.lost = run.lost || block.gap;

  std::size_t const count = run.input.count;
  auto const *const samples = std::get<std::vector<std::complex<float>>>(run.channel_of(block).data).data();
  std::vector<std::shared_ptr<device::Frame const>> out;
  for(std::size_t offset = 0; offset < count;) {
    if(run.into < run.need) {
      if(run.into == 0) {
        run.started = block.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                       std::chrono::duration<double>(static_cast<double>(count - offset) / run.input.rate));
      }
      run.overload = run.overload || block.overload;
      run.uncalibrated = run.uncalibrated || block.uncalibrated;
      std::size_t const take = std::min({run.need - run.into, count - offset, chunk});
      run.mix(samples + offset, take);
      run.filter();
      run.reduce();
      run.into += take;
      run.position += take;
      offset += take;
      if(run.into == run.need) {
        run.finish(block, schema, out);
      }
    } else { // between two captures
      std::size_t const skip = std::min(run.period - run.into, count - offset);
      run.into += skip;
      run.position += skip;
      offset += skip;
    }
    if(run.into == run.period) {
      run.into = 0;
      run.clear_capture();
    }
  }
  return out;
}

} // namespace rfbench::measure
