// The spectrum of an IQ stream: windowed FFTs without overlap over pocketfft, combined per update in power.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include "pocketfft_hdronly.h"

#include "rfbench/measure/spectrum.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

using std::views::iota;

constexpr std::size_t auto_points = 4096;
constexpr double min_points = 64;
constexpr double max_points = 65536;
constexpr double updates_per_second = 30;
constexpr double power_floor = 1e-30;          // -300 dB
constexpr double volts_to_dbm_offset = 10;     // a complex amplitude A in V at 50 ohm: |A|^2 / 100 W = 20 log10 A + 10 dBm
constexpr std::string_view stream_suffix = ".spectrum";

// The cosine-sum coefficients of the periodic windows, in the order of SpectrumWindow: w = sum (-1)^k a_k cos(2 pi k n / N).
struct WindowRow {
  std::string_view name;
  std::array<double, 5> a;
};
constexpr std::array<WindowRow, 4> windows{{
    {"rectangle", {1, 0, 0, 0, 0}},
    {"hann", {0.5, 0.5, 0, 0, 0}},
    {"blackman_harris", {0.35875, 0.48829, 0.14128, 0.01168, 0}},
    {"flat_top", {0.21557895, 0.41663158, 0.277263158, 0.083578947, 0.006947368}},
}};

// The equivalent noise bandwidth of a cosine-sum window in bins: (a0^2 + sum a_k^2 / 2) / a0^2.
double enbw_bins(std::array<double, 5> const &a) {
  double squares = a[0] * a[0];
  for (std::size_t const k : iota(std::size_t{1}, a.size())) {
    squares += a[k] * a[k] / 2;
  }
  return squares / (a[0] * a[0]);
}

device::Parameter tag_parameter(char const *id, char const *tag, device::Type type) {
  device::Parameter parameter{};
  parameter.id = id;
  parameter.tag = tag;
  parameter.type = type;
  parameter.access = device::Access::read;
  parameter.shapes_data = true;
  return parameter;
}

// Whether a provenance entry describes the device's own trace or RBW filter, which a computed spectrum does not have.
bool of_the_device_trace(device::Schema const &schema, device::Id const &id) {
  auto const *const parameter = parameter_with_id(schema, id);
  if (parameter == nullptr) {
    return false;
  }
  std::string_view const tag = parameter->tag;
  return tag == "spectrum.rbw" || tag == "spectrum.vbw" || tag == "spectrum.enbw_ratio" || tag == "spectrum.detector" ||
         tag == "spectrum.trace_mode" || tag == "spectrum.average_domain" || tag == "spectrum.average_count";
}

} // namespace

void add_spectrum_streams(device::Schema &schema) {
  if (tagged(schema, "iq.center") == nullptr || tagged(schema, "iq.sample_rate") == nullptr) {
    return;
  }
  std::vector<device::Stream> computed;
  for (auto const &stream : schema.streams) {
    if (stream.kind != device::StreamKind::iq) {
      continue;
    }
    device::Stream spectrum = stream;
    spectrum.id += stream_suffix;
    spectrum.label = (stream.label.empty() ? stream.id : stream.label) + " spectrum";
    spectrum.kind = device::StreamKind::trace;
    spectrum.source = stream.id;
    computed.push_back(std::move(spectrum));
  }
  std::ranges::move(computed, std::back_inserter(schema.streams));
}

device::Schema spectrum_schema(device::Schema const &schema) {
  device::Schema result = schema;
  auto detector = tag_parameter("fft.detector", "spectrum.detector", device::Type::choice);
  detector.choices = {device::Choice{.id = "average", .label = "Average", .tag_value = "rms"},
                      device::Choice{.id = "peak", .label = "Peak", .tag_value = "peak"}};
  result.parameters.insert(result.parameters.begin(),
                           {tag_parameter("fft.rbw", "spectrum.rbw", device::Type::real),
                            tag_parameter("fft.enbw_ratio", "spectrum.enbw_ratio", device::Type::real),
                            std::move(detector)});
  return result;
}

struct IqSpectrum::State {
  SpectrumSpec spec;

  // What the running computation was built for; a change restarts it.
  double rate = 0;
  double center = 0;
  std::uint64_t settings_sequence = 0;
  std::uint64_t last_sequence = 0;
  double next_x = 0; // where the next block starts in stream time
  std::size_t channel_count = 0;

  std::size_t size = 0;
  std::vector<float> window;
  double window_sum = 0;
  std::unique_ptr<pocketfft::detail::pocketfft_c<float>> plan;
  std::vector<std::complex<float>> buffer;                       // scratch for one windowed FFT
  std::vector<std::vector<std::complex<float>>> pending;         // per channel, the samples not yet a whole FFT
  std::vector<std::vector<double>> power;                        // per channel, the combined |X|^2
  std::size_t ffts = 0;                                          // FFTs combined so far
  bool overload = false;
  bool uncalibrated = false;
  bool lost = false;                                             // the next frame says gap
  std::chrono::system_clock::time_point started;
  std::uint64_t emitted = 0;

  void clear() {
    for (auto &samples : pending) {
      samples.clear();
    }
    for (auto &bins : power) {
      std::ranges::fill(bins, 0.0);
    }
    ffts = 0;
    overload = false;
    uncalibrated = false;
  }

  void build(double new_rate, std::size_t channels) {
    auto const &row = windows[static_cast<std::size_t>(spec.window)];
    double const wanted = spec.rbw > 0 ? enbw_bins(row.a) * new_rate / spec.rbw : static_cast<double>(auto_points);
    size = pocketfft::detail::util::good_size_cmplx(
        static_cast<std::size_t>(std::llround(std::clamp(wanted, min_points, max_points))));
    window.resize(size);
    window_sum = 0;
    for (std::size_t const n : iota(std::size_t{0}, size)) {
      double const phase = 2.0 * std::numbers::pi * static_cast<double>(n) / static_cast<double>(size);
      double value = 0;
      for (std::size_t const k : iota(std::size_t{0}, row.a.size())) {
        value += (k % 2 == 0 ? row.a[k] : -row.a[k]) * std::cos(static_cast<double>(k) * phase);
      }
      window[n] = static_cast<float>(value);
      window_sum += value;
    }
    plan = std::make_unique<pocketfft::detail::pocketfft_c<float>>(size);
    buffer.resize(size);
    pending.assign(channels, {});
    power.assign(channels, std::vector<double>(size));
    channel_count = channels;
    rate = new_rate;
    clear();
  }

  // Windows, transforms and combines the FFT of `size` samples.
  void transform(std::size_t channel, std::complex<float> const *samples) {
    for (std::size_t const n : iota(std::size_t{0}, size)) {
      buffer[n] = samples[n] * window[n];
    }
    plan->exec(reinterpret_cast<pocketfft::detail::cmplx<float> *>(buffer.data()), 1.0F, true);
    auto *const bins = power[channel].data();
    bool const peak = spec.detector == SpectrumDetector::peak;
    for (std::size_t const k : iota(std::size_t{0}, size)) {
      double const value = std::norm(buffer[k]);
      bins[k] = peak ? std::max(bins[k], value) : bins[k] + value;
    }
  }

  std::shared_ptr<device::Frame const> finish(device::Frame const &block, device::Schema const &schema) {
    auto frame = std::make_shared<device::Frame>();
    frame->stream = block.stream + std::string{stream_suffix};
    frame->sequence = ++emitted;
    frame->settings_sequence = settings_sequence;
    frame->time_start = started;
    frame->time = block.time;
    double const spacing = rate / static_cast<double>(size);
    double const start = center - static_cast<double>(size / 2) * spacing;
    frame->x = device::Axis{.points = device::Grid{.start = start,
                                                   .stop = start + static_cast<double>(size - 1) * spacing,
                                                   .count = static_cast<std::uint32_t>(size)},
                            .unit = "Hz"};
    frame->gap = lost;
    frame->overload = overload;
    frame->uncalibrated = uncalibrated;
    lost = false;
    double const combined = spec.detector == SpectrumDetector::peak ? 1.0 : static_cast<double>(ffts);
    for (std::size_t const channel : iota(std::size_t{0}, channel_count)) {
      auto const &input = block.channels[channel];
      bool const volts = input.unit == "V";
      double const reference = 20.0 * std::log10(window_sum) - (volts ? volts_to_dbm_offset : 0.0);
      std::vector<float> levels(size);
      for (std::size_t const index : iota(std::size_t{0}, size)) {
        // the negative frequencies are the upper half of the transform
        double const value = power[channel][(index + (size - size / 2)) % size] / combined;
        levels[index] = static_cast<float>(10.0 * std::log10(std::max(value, power_floor)) - reference);
      }
      frame->channels.push_back(
          device::Channel{.id = input.id, .unit = volts ? "dBm" : "dBFS", .data = std::move(levels)});
    }
    for (auto const &entry : block.provenance) {
      if (!of_the_device_trace(schema, entry.first)) {
        frame->provenance.push_back(entry);
      }
    }
    auto const &row = windows[static_cast<std::size_t>(spec.window)];
    frame->provenance.emplace_back("fft.rbw", enbw_bins(row.a) * spacing);
    frame->provenance.emplace_back("fft.enbw_ratio", 1.0);
    frame->provenance.emplace_back(
        "fft.detector", std::string{spec.detector == SpectrumDetector::peak ? "peak" : "average"});
    frame->provenance.emplace_back("fft.window", std::string{row.name});
    frame->provenance.emplace_back("fft.size", static_cast<std::int64_t>(size));
    frame->provenance.emplace_back("fft.averages", static_cast<std::int64_t>(ffts));
    clear_update();
    return frame;
  }

  // Starts the next update; the samples that are not yet a whole FFT stay.
  void clear_update() {
    for (auto &bins : power) {
      std::ranges::fill(bins, 0.0);
    }
    ffts = 0;
    overload = false;
    uncalibrated = false;
  }
};

IqSpectrum::IqSpectrum(SpectrumSpec spec) : state(std::make_unique<State>()) { state->spec = spec; }
IqSpectrum::IqSpectrum(IqSpectrum &&) noexcept = default;
IqSpectrum &IqSpectrum::operator=(IqSpectrum &&) noexcept = default;
IqSpectrum::~IqSpectrum() = default;

void IqSpectrum::drop() {
  state->lost = true;
  state->clear();
}

std::vector<std::shared_ptr<device::Frame const>> IqSpectrum::add(device::Frame const &block,
                                                                  device::Schema const &schema) {
  auto &s = *state;
  auto const rate = number_of(block, schema, "iq.sample_rate");
  auto const center = number_of(block, schema, "iq.center");
  if (!rate || !center || !(*rate > 0) || block.channels.empty() ||
      !std::ranges::all_of(block.channels, [&](device::Channel const &channel) {
        auto const *const data = std::get_if<std::vector<std::complex<float>>>(&channel.data);
        return data != nullptr && data->size() == std::get<std::vector<std::complex<float>>>(block.channels[0].data).size();
      })) {
    return {};
  }
  auto const *const grid = std::get_if<device::Grid>(&block.x.points);
  if (*rate != s.rate || block.channels.size() != s.channel_count) {
    s.build(*rate, block.channels.size());
  } else if (block.gap || block.sequence != s.last_sequence + 1 || block.settings_sequence != s.settings_sequence ||
             *center != s.center || (grid != nullptr && std::abs(grid->start - s.next_x) > 0.5 / s.rate)) {
    s.clear();
  }
  s.lost = s.lost || block.gap;
  s.center = *center;
  s.settings_sequence = block.settings_sequence;
  s.last_sequence = block.sequence;
  s.next_x = grid != nullptr ? grid->stop : 0;

  std::size_t const count = std::get<std::vector<std::complex<float>>>(block.channels[0].data).size();
  auto const per_update = static_cast<std::size_t>(s.rate / updates_per_second);
  std::vector<std::shared_ptr<device::Frame const>> out;
  std::size_t offset = 0;
  while (offset < count) {
    if (s.ffts == 0 && s.pending[0].empty()) {
      s.started = block.time - std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                   std::chrono::duration<double>(static_cast<double>(count - offset) / s.rate));
    }
    s.overload = s.overload || block.overload;
    s.uncalibrated = s.uncalibrated || block.uncalibrated;
    std::size_t const held = s.pending[0].size();
    std::size_t const take = std::min(s.size - held, count - offset);
    for (std::size_t const channel : iota(std::size_t{0}, s.channel_count)) {
      auto const *const samples = std::get<std::vector<std::complex<float>>>(block.channels[channel].data).data() + offset;
      if (held == 0 && take == s.size) { // a whole FFT inside the block: no copy
        s.transform(channel, samples);
        continue;
      }
      s.pending[channel].insert(s.pending[channel].end(), samples, samples + take);
      if (s.pending[channel].size() == s.size) {
        s.transform(channel, s.pending[channel].data());
        s.pending[channel].clear();
      }
    }
    offset += take;
    if (held + take == s.size && ++s.ffts * s.size >= per_update) {
      out.push_back(s.finish(block, schema));
    }
  }
  return out;
}

} // namespace rfbench::measure
