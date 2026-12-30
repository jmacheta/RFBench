#include "generator.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <map>
#include <numbers>
#include <ranges>
#include <utility>

#include "rfbench/device/helpers.hpp"

#include "fft.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// Share of the sample rate, each side of the LO: below the anti-alias roll-off.
constexpr double usable_half_band = 0.4;
constexpr std::size_t block_size = 4096;
constexpr long write_timeout_us = 50000;
// writeStream codes (SoapySDR/Errors.h)
constexpr long soapysdr_timeout = -1;
constexpr long soapysdr_underflow = -7;
// ponytail: underruns are estimated from the host clock where the driver reports none; a shorter gap is within the jitter of
// the writes and the samples the driver holds.
constexpr auto underrun_slack = std::chrono::milliseconds(10);
// The device's own rounding stays below it: the LMS7002M's PAD has steps of 2 dB.
constexpr double gain_tolerance_db = 2.0;
// After some TX filter calibrations the LMS7002M's IAMP goes no lower.
constexpr double iamp_floor_db = -6.0;
// Above the synthesizer steps of the AD9363 (a few Hz) and the LMS7002M (under 30 Hz).
constexpr double lo_tolerance_hz = 1e3;

constexpr double modulation_limit_hz = 1e7;
constexpr double level_floor_dbfs = -90;

constexpr unsigned table_bits = 14;
constexpr double phase_turn = 4294967296.0; // one turn of the 32-bit phase

std::complex<float> phasor(std::uint32_t phase) {
  static std::array<std::complex<float>, 1U << table_bits> const table = [] {
    std::array<std::complex<float>, 1U << table_bits> out{};
    for(std::size_t index = 0; index < out.size(); ++index) {
      double const angle = 2 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(out.size());
      out[index] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
    }
    return out;
  }();
  return table[phase >> (32U - table_bits)];
}

std::uint32_t phase_step(double offset_hz, double sample_rate) {
  return static_cast<std::uint32_t>(static_cast<std::int64_t>(std::llround(offset_hz / sample_rate * phase_turn)));
}

constexpr std::array<std::string_view, 4> waveform_ids = {"cw", "am", "fm", "two_tone"};

double span_min(std::vector<SoapyRange> const &ranges) { return ranges.empty() ? 0 : ranges.front().min; }
double span_max(std::vector<SoapyRange> const &ranges) { return ranges.empty() ? 0 : ranges.back().max; }
// A value between two ranges goes to the upper one, as SoapyLMS7 does with its TX filter.
double clamp_to(double value, std::vector<SoapyRange> const &ranges) {
  for(SoapyRange const &range : ranges) {
    if(value <= range.max) {
      return std::max(value, range.min);
    }
  }
  return ranges.empty() ? value : span_max(ranges);
}

Result<void> invalid(std::string message) {
  return std::unexpected{Error{.code = Code::invalid_argument, .message = std::move(message), .id = "generator.output"}};
}

} // namespace

std::vector<std::string> unique_ids(std::vector<std::string> const &names) {
  std::vector<std::string> ids;
  ids.reserve(names.size());
  std::map<std::string, int> counts; // base id -> names sanitized to it so far
  for(std::string const &name : names) {
    std::string base;
    for(char const character : name) {
      base += std::isalnum(static_cast<unsigned char>(character)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(character))) : '_';
    }
    int const count = ++counts[base];
    ids.push_back(count == 1 ? base : base + "_" + std::to_string(count));
  }
  return ids;
}

double Modulation::reach_hz() const {
  double const offset = std::abs(offset_hz);
  switch(waveform) {
  case Waveform::cw:
    return offset;
  case Waveform::am:
    return offset + rate_hz;
  case Waveform::fm:
    return offset + deviation_hz + rate_hz; // Carson's rule
  case Waveform::two_tone:
    return offset + (spacing_hz / 2);
  }
  return offset;
}

void WaveformSource::set(Modulation const &wanted, double sample_rate) {
  modulation = wanted;
  carrier_step = phase_step(wanted.offset_hz, sample_rate);
  deviation_step = wanted.deviation_hz / sample_rate * phase_turn;
  modulator_step = phase_step(wanted.waveform == Waveform::two_tone ? wanted.spacing_hz / 2 : wanted.rate_hz, sample_rate);
}

void WaveformSource::repeat(std::vector<std::complex<float>> samples) {
  period = std::move(samples);
  position = 0;
}

std::vector<std::complex<float>> comb_samples(Comb const &comb, double amplitude) {
  RFBENCH_ASSERT(amplitude >= 0 && amplitude <= 1);
  std::vector<std::complex<float>> samples(comb.size);
  if(comb.size == 0 || comb.last < comb.first || comb.last >= comb.size) {
    return samples;
  }
  std::size_t const tones = comb.last - comb.first + 1;
  for(std::size_t tone = 0; tone < tones; ++tone) {
    double const phase = std::numbers::pi * static_cast<double>(tone) * static_cast<double>(tone) / static_cast<double>(tones);
    // The spectrum is conjugated, so the forward transform and a second conjugation make the inverse one.
    samples[(comb.size - comb.last + tone + (comb.size / 2)) % comb.size] = {static_cast<float>(std::cos(phase)),
                                                                             static_cast<float>(-std::sin(phase))};
  }
  radix2_fft(samples);
  float peak = 0;
  for(std::complex<float> const &sample : samples) {
    peak = std::max(peak, std::abs(sample));
  }
  RFBENCH_ASSERT(peak > 0);
  float const scale = static_cast<float>(amplitude) / peak;
  for(std::complex<float> &sample : samples) {
    sample = std::conj(sample) * scale;
  }
  return samples;
}

void WaveformSource::fill(std::span<std::complex<float>> block) {
  if(!period.empty()) {
    for(std::complex<float> &sample : block) {
      sample = period[position];
      position = (position + 1) % period.size();
    }
    return;
  }
  auto const amplitude = static_cast<float>(modulation.amplitude);
  auto const depth = static_cast<float>(modulation.depth);
  for(std::complex<float> &sample : block) {
    switch(modulation.waveform) {
    case Waveform::cw:
      sample = amplitude * phasor(carrier);
      break;
    case Waveform::am: // the amplitude is the envelope's peak
      sample = amplitude * (1 + (depth * phasor(modulator).real())) / (1 + depth) * phasor(carrier);
      break;
    case Waveform::fm: // the frequency swings, so that a high index makes no phase steps
      sample = amplitude * phasor(carrier);
      carrier += static_cast<std::uint32_t>(static_cast<std::int64_t>(deviation_step * static_cast<double>(phasor(modulator).real())));
      break;
    case Waveform::two_tone: // e(c+m) + e(c-m), the amplitude being the peak of the sum
      sample = amplitude * phasor(modulator).real() * phasor(carrier);
      break;
    }
    carrier += carrier_step;
    modulator += modulator_step;
  }
}

bool Generator::read_capabilities() {
  num_channels = sdr.num_channels(soapysdr_tx);
  if(num_channels == 0) {
    return false;
  }
  frequency_range = sdr.frequency_range(soapysdr_tx, channel);
  bandwidth_range = sdr.bandwidth_range(soapysdr_tx, channel);
  elements = sdr.list_gains(soapysdr_tx, channel);
  element_ids = unique_ids(elements);
  for(std::string const &element : elements) {
    element_ranges.push_back(sdr.gain_range(soapysdr_tx, channel, element));
    gains.push_back(element_ranges.back().min);
  }
  antennas = sdr.list_antennas(soapysdr_tx, channel);
  antenna_ids = unique_ids(antennas);
  antenna = sdr.get_antenna(soapysdr_tx, channel);
  bandwidth = sdr.get_bandwidth(soapysdr_tx, channel);
  double const held_lo = clamp_to(sdr.get_frequency(soapysdr_tx, channel), frequency_range);
  frequency_hz = held_lo + modulation.offset_hz;
  modulation.amplitude = std::pow(10.0, level_dbfs / 20);
  return true;
}

device::Result<void> Generator::power_down() {
  for(std::size_t const transmitter : std::views::iota(std::size_t{0}, num_channels)) {
    for(std::size_t index = 0; index < elements.size(); ++index) {
      if(auto const set = sdr.set_gain(soapysdr_tx, transmitter, elements[index], element_ranges[index].min); !set.has_value()) {
        return set;
      }
    }
  }
  auto const handle = sdr.setup_stream(soapysdr_tx, "CF32", {channel}, {{"skipCal", "true"}});
  if(!handle.has_value()) {
    return std::unexpected(handle.error());
  }
  sdr.close_stream(*handle);
  return {};
}

void Generator::add_to_schema(Schema &schema) const {
  auto add = [&schema](Id const &id, std::string const &label, std::string description, Type type, std::string unit, double low,
                       double high) -> Parameter & {
    Parameter built = described(param(id, label, type, std::move(unit), {}, true), std::move(description));
    if(low < high) {
      built.ranges = {Range{.min = low, .max = high, .step = 0}};
    }
    built.group = "generator";
    return schema.parameters.emplace_back(std::move(built));
  };
  auto choices = [](Parameter &param, std::vector<std::string> const &ids, std::vector<std::string> const &labels) {
    for(std::size_t index = 0; index < ids.size(); ++index) {
      param.choices.push_back(Choice{.id = ids[index], .label = labels[index], .tag_value = ""});
    }
  };
  schema.groups.push_back(Group{.id = "generator", .label = "Generator", .parent = ""});
  add("generator.output", "Output", "the transmitter; off at every open.", Type::boolean, "", 0, 0).tag = "generator.output";
  add("generator.tracking", "Tracking",
      "the output follows the receiver's sweep: the trace is the response between the transmitter and the receiver.", Type::boolean, "", 0, 0)
      .tag = "generator.tracking";
  if(num_channels > 1) {
    Parameter &transmitter = add("generator.channel", "Transmitter", "the TX channel the output uses.", Type::choice, "", 0, 0);
    for(std::size_t const index : std::views::iota(std::size_t{0}, num_channels)) {
      auto const number = std::to_string(index + 1);
      transmitter.choices.push_back(Choice{.id = "tx" + number, .label = "TX" + number, .tag_value = ""});
    }
  }
  if(antennas.size() > 1) {
    choices(add("generator.antenna", "TX antenna", "the transmit antenna port.", Type::choice, "", 0, 0), antenna_ids, antennas);
  }
  AppliesWhen const fixed_carrier{.id = "generator.tracking", .values = {"false"}};
  Parameter &carrier = add("generator.frequency", "Frequency", "the carrier: the TX LO plus the offset.", Type::real, "Hz", span_min(frequency_range),
                           span_max(frequency_range));
  carrier.tag = "generator.frequency";
  carrier.applies_when = fixed_carrier;
  add("generator.offset", "LO offset", "the carrier's baseband frequency, which keeps the LO leakage off the carrier.", Type::real, "Hz",
      -modulation_limit_hz, modulation_limit_hz)
      .applies_when = fixed_carrier;
  add("generator.digital_level", "Digital level", "the waveform's peak against the converter's full scale.", Type::real, "dBFS", level_floor_dbfs, 0);
  Parameter &shape = add("generator.waveform", "Waveform", "what the carrier is modulated with.", Type::choice, "", 0, 0);
  shape.applies_when = fixed_carrier;
  choices(shape, {std::string{"cw"}, "am", "fm", "two_tone"}, {std::string{"CW"}, "AM", "FM", "Two tones"});
  add("generator.mod_rate", "Modulation rate", "the modulating sine of AM and FM.", Type::real, "Hz", 1, modulation_limit_hz).applies_when =
      AppliesWhen{.id = "generator.waveform", .values = {"am", "fm"}};
  add("generator.depth", "AM depth", "the depth of the amplitude modulation.", Type::real, "%", 0, 100).applies_when =
      AppliesWhen{.id = "generator.waveform", .values = {"am"}};
  add("generator.deviation", "FM deviation", "the peak frequency deviation of FM.", Type::real, "Hz", 0, modulation_limit_hz).applies_when =
      AppliesWhen{.id = "generator.waveform", .values = {"fm"}};
  add("generator.spacing", "Tone spacing", "the distance between the two tones.", Type::real, "Hz", 1, modulation_limit_hz).applies_when =
      AppliesWhen{.id = "generator.waveform", .values = {"two_tone"}};
  for(std::size_t index = 0; index < elements.size(); ++index) {
    add("generator.gain." + element_ids[index], elements[index] + " gain", "the transmit gain; more is stronger.", Type::real, "dB",
        element_ranges[index].min, element_ranges[index].max);
  }
  if(!bandwidth_range.empty()) {
    add("generator.bandwidth", "TX bandwidth", "the analogue bandwidth of the transmit filter.", Type::real, "Hz", span_min(bandwidth_range),
        span_max(bandwidth_range));
  }
  auto &count = add("generator.underruns", "TX underruns", "how often the transmitter ran out of samples.", Type::integer, "", 0, 0);
  count.access = Access::read;
  count.shapes_data = false;
  auto &why = add("generator.fault", "TX fault", "why the output switched itself off.", Type::text, "", 0, 0);
  why.access = Access::read;
  why.shapes_data = false;
}

Value Generator::value_of(Id const &id) const {
  if(id == "generator.output") {
    return Value{reads_on()};
  }
  if(id == "generator.tracking") {
    return Value{tracking};
  }
  if(id == "generator.channel") {
    return num_channels > 1 ? Value{"tx" + std::to_string(channel + 1)} : Value{};
  }
  if(id == "generator.frequency") {
    return Value{frequency_hz};
  }
  if(id == "generator.offset") {
    return Value{modulation.offset_hz};
  }
  if(id == "generator.digital_level") {
    return Value{level_dbfs};
  }
  if(id == "generator.waveform") {
    return Value{std::string{waveform_ids[static_cast<std::size_t>(modulation.waveform)]}};
  }
  if(id == "generator.mod_rate") {
    return Value{modulation.rate_hz};
  }
  if(id == "generator.depth") {
    return Value{modulation.depth * 100};
  }
  if(id == "generator.deviation") {
    return Value{modulation.deviation_hz};
  }
  if(id == "generator.spacing") {
    return Value{modulation.spacing_hz};
  }
  for(std::size_t index = 0; index < elements.size(); ++index) {
    if(id == "generator.gain." + element_ids[index]) {
      return Value{gains[index]};
    }
  }
  if(id == "generator.antenna") {
    auto const found = std::ranges::find(antennas, antenna);
    return found == antennas.end() ? Value{} : Value{antenna_ids[static_cast<std::size_t>(found - antennas.begin())]};
  }
  if(id == "generator.bandwidth") {
    return bandwidth > 0 ? Value{bandwidth} : Value{}; // SoapyLMS7 reads -1 while none was set
  }
  if(id == "generator.underruns") {
    return Value{static_cast<std::int64_t>(underruns())};
  }
  if(id == "generator.fault") {
    return Value{fault()};
  }
  return Value{};
}

WriteResult Generator::select_channel(std::string const &wanted) {
  WriteResult result{.id = "generator.channel", .outcome = Outcome::applied, .value = Value{wanted}, .message = {}};
  std::size_t const next = wanted == "tx2" ? 1 : 0;
  if(next == channel) {
    return result;
  }
  if(auto const stopped = off(); !stopped.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = stopped.error().message;
    return result;
  }
  channel = next;
  return result;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one branch per generator setting
WriteResult Generator::write(Id const &id, Value const &value) {
  WriteResult result{};
  result.id = id;
  result.outcome = Outcome::rejected;
  double const number = as_number(value).value_or(0);
  auto const *const text = std::get_if<std::string>(&value);

  bool const sets_strength = id == "generator.frequency" || id == "generator.offset" || id.starts_with("generator.gain.");
  if(sets_strength && stuck.load()) {
    result.message = fault();
    return result;
  }

  if(id == "generator.channel") {
    return select_channel(*text);
  }

  Modulation wanted = modulation;
  double carrier = frequency_hz;
  double level = level_dbfs;
  double next_bandwidth = bandwidth;
  std::string next_antenna = antenna;
  std::optional<std::size_t> element;
  double next_gain = 0;
  double applied = number;
  if(id == "generator.waveform") {
    // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
    auto const found = std::ranges::find(waveform_ids, *text);
    wanted.waveform = static_cast<Waveform>(found - waveform_ids.begin());
  } else if(id == "generator.antenna") {
    auto const found = std::ranges::find(antenna_ids, *text);
    next_antenna = antennas[static_cast<std::size_t>(found - antenna_ids.begin())];
  } else if(id == "generator.frequency") {
    applied = carrier = clamp_to(clamp_to(number, frequency_range) - wanted.offset_hz, frequency_range) + wanted.offset_hz;
  } else if(id == "generator.offset") {
    applied = wanted.offset_hz = std::clamp(number, -modulation_limit_hz, modulation_limit_hz);
    carrier = clamp_to(clamp_to(carrier, frequency_range) - applied, frequency_range) + applied;
  } else if(id == "generator.digital_level") {
    applied = level = std::clamp(number, level_floor_dbfs, 0.0);
    wanted.amplitude = std::pow(10.0, level / 20);
  } else if(id == "generator.mod_rate") {
    applied = wanted.rate_hz = std::clamp(number, 1.0, modulation_limit_hz);
  } else if(id == "generator.depth") {
    applied = std::clamp(number, 0.0, 100.0);
    wanted.depth = applied / 100;
  } else if(id == "generator.deviation") {
    applied = wanted.deviation_hz = std::clamp(number, 0.0, modulation_limit_hz);
  } else if(id == "generator.spacing") {
    applied = wanted.spacing_hz = std::clamp(number, 1.0, modulation_limit_hz);
  } else if(id == "generator.bandwidth") {
    applied = next_bandwidth = clamp_to(number, bandwidth_range);
  } else {
    for(std::size_t index = 0; index < elements.size(); ++index) {
      if(id == "generator.gain." + element_ids[index]) {
        element = index;
        applied = next_gain = std::clamp(number, element_ranges[index].min, element_ranges[index].max);
      }
    }
    if(!element.has_value()) {
      result.message = "not writable";
      return result;
    }
  }
  if(is_on()) {
    if(auto const why = refusal(wanted, rate); why.has_value()) {
      result.message = *why;
      return result;
    }
  }

  if(is_on()) {
    pause();
  }
  bool const live = is_on(); // asked after the join: the thread may have switched off meanwhile
  modulation = wanted;
  level_dbfs = level;
  Result<void> sent{};
  if(live) {
    frequency_hz = carrier;
    bandwidth = next_bandwidth;
    antenna = next_antenna;
    if(element.has_value()) {
      gains[*element] = next_gain;
      sent = set_gain(*element);
      applied = gains[*element];
    } else if(id == "generator.frequency" || id == "generator.offset") {
      sent = set_lo();
    } else if(id == "generator.bandwidth") {
      sent = sdr.set_bandwidth(soapysdr_tx, channel, bandwidth);
      bandwidth = sdr.get_bandwidth(soapysdr_tx, channel);
      applied = bandwidth;
    } else if(id == "generator.antenna") {
      sent = sdr.set_antenna(soapysdr_tx, channel, antenna);
    }
    if(sent.has_value()) {
      load_source();
      launch();
    } else {
      fail(sent.error().message);
      (void)off(); // NOLINT(bugprone-unused-return-value): the fault says why, or that the off failed
    }
  } else {
    frequency_hz = carrier;
    bandwidth = next_bandwidth;
    antenna = next_antenna;
    if(element.has_value()) {
      gains[*element] = next_gain;
    }
  }
  if(!sent.has_value()) {
    result.message = sent.error().message;
    return result;
  }
  result.value = value_of(id);
  bool const as_asked = text != nullptr || std::abs(applied - number) <= 1e-6 + (1e-9 * std::abs(number));
  result.outcome = as_asked ? Outcome::applied : Outcome::coerced;
  return result;
}

std::optional<std::string> Generator::refusal(Modulation const &wanted, double sample_rate) const {
  // The tracked tones are the receiver's own bins, inside its band by construction.
  if(!tracking && wanted.reach_hz() > usable_half_band * sample_rate) {
    return "the waveform reaches " + std::to_string(std::llround(wanted.reach_hz())) + " Hz from the TX LO, more than the sample rate " +
           std::to_string(std::llround(sample_rate)) + " S/s holds; lower the offset and the modulation, or widen the span";
  }
  return std::nullopt;
}

Result<void> Generator::switch_on(double sample_rate) {
  if(stuck.load()) {
    return std::unexpected{Error{.code = Code::device_error, .message = fault(), .id = "generator.output"}};
  }
  if(is_on()) {
    return {};
  }
  if(auto const stopped = off(); !stopped.has_value()) { // what a fault left
    return stopped;
  }
  if(auto const why = refusal(sample_rate); why.has_value()) {
    return invalid(*why);
  }
  {
    std::scoped_lock const lock{fault_mutex};
    fault_message.clear();
  }
  faulted = false;
  underrun_count = 0;
  touched = true;
  auto started = start(sample_rate);
  if(!started.has_value()) {
    (void)off(); // NOLINT(bugprone-unused-return-value): the start's error is the one to report
  }
  return started;
}

// Everything that sets the output's strength is written and checked while no stream runs.
Result<void> Generator::start(double sample_rate) {
  if(auto const set = set_rate(sample_rate); !set.has_value()) {
    return set;
  }
  if(auto const set = set_lo(); !set.has_value()) {
    return set;
  }
  if(antennas.size() > 1) {
    if(auto const set = sdr.set_antenna(soapysdr_tx, channel, antenna); !set.has_value()) {
      return set;
    }
  }
  if(!bandwidth_range.empty() && bandwidth > 0) {
    if(auto const set = sdr.set_bandwidth(soapysdr_tx, channel, bandwidth); !set.has_value()) {
      return set;
    }
    bandwidth = sdr.get_bandwidth(soapysdr_tx, channel);
  }
  for(std::size_t index = 0; index < elements.size(); ++index) {
    if(auto const set = set_gain(index); !set.has_value()) {
      return set;
    }
  }
  // skipCal: SoapyLMS7 otherwise calibrates the transmitter in activateStream.
  auto const handle = sdr.setup_stream(soapysdr_tx, "CF32", {channel}, {{"skipCal", "true"}});
  if(!handle.has_value()) {
    return std::unexpected(handle.error());
  }
  stream = *handle;
  if(auto const activated = sdr.activate_stream(stream); !activated.has_value()) {
    return activated;
  }
  on = true;
  load_source();
  launch();
  return {};
}

void Generator::load_source() {
  source.set(modulation, rate);
  source.repeat(tracking ? comb_samples(comb, modulation.amplitude) : std::vector<std::complex<float>>{});
}

Result<void> Generator::set_tracking(bool wanted) {
  if(wanted == tracking) {
    return {};
  }
  if(auto const stopped = off(); !stopped.has_value()) {
    return stopped;
  }
  tracking = wanted;
  return {};
}

void Generator::track(double receiver_lo, Comb const &wanted) {
  bool const moved = receiver_lo != tracked_lo_hz || wanted != comb;
  bool const reshaped = wanted != comb;
  tracked_lo_hz = receiver_lo;
  comb = wanted;
  if(!is_on() || !moved) {
    return;
  }
  pause();
  if(!is_on()) {
    return; // the thread switched off before the join
  }
  if(auto const set = set_lo(); !set.has_value()) {
    fail(set.error().message);
    (void)off(); // NOLINT(bugprone-unused-return-value): the fault says why, or that the off failed
    return;
  }
  if(reshaped) {
    load_source();
  }
  launch();
}

Result<void> Generator::set_rate(double sample_rate) {
  if(auto const set = sdr.set_sample_rate(soapysdr_tx, channel, sample_rate); !set.has_value()) {
    return set;
  }
  rate = sdr.get_sample_rate(soapysdr_tx, channel);
  if(rate <= 0) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: no TX sample rate reads back", .id = ""}};
  }
  if(auto const why = refusal(rate); why.has_value()) {
    return invalid(*why);
  }
  return {};
}

// Reads it back: a driver that drops the write would transmit elsewhere.
Result<void> Generator::set_lo() {
  double const wanted = lo_hz();
  if(auto const set = sdr.set_frequency(soapysdr_tx, channel, wanted); !set.has_value()) {
    return set;
  }
  if(retune_receiver) {
    if(auto const set = retune_receiver(); !set.has_value()) {
      return set;
    }
  }
  double const back = sdr.get_frequency(soapysdr_tx, channel);
  if(!(std::abs(back - wanted) <= lo_tolerance_hz)) {
    return std::unexpected{Error{.code = Code::device_error,
                                 .message = "soapy: the TX LO reads " + std::to_string(back) + " Hz after " + std::to_string(wanted) + " Hz was set",
                                 .id = ""}};
  }
  return {};
}

// Reads it back: a device that answers more than was asked is not switched on.
Result<void> Generator::set_gain(std::size_t element) {
  double const wanted = gains[element];
  if(auto const set = sdr.set_gain(soapysdr_tx, channel, elements[element], wanted); !set.has_value()) {
    return set;
  }
  double const back = sdr.get_gain(soapysdr_tx, channel, elements[element]);
  double const reachable = elements[element] == "IAMP" ? std::max(wanted, iamp_floor_db) : wanted;
  if(!(back <= reachable + gain_tolerance_db)) {
    return std::unexpected{Error{.code = Code::device_error,
                                 .message = "soapy: the TX gain " + elements[element] + " reads " + std::to_string(back) + " dB after " +
                                            std::to_string(wanted) + " dB was set",
                                 .id = ""}};
  }
  gains[element] = std::clamp(back, element_ranges[element].min, element_ranges[element].max);
  return {};
}

Result<void> Generator::shut_down() {
  Result<void> first{};
  auto keep = [&first](Result<void> step) {
    if(!step.has_value() && first.has_value()) {
      first = std::move(step);
    }
  };
  // The gain first: it mutes at once, whatever the stream calls do afterwards.
  for(std::size_t index = 0; index < elements.size(); ++index) {
    keep(sdr.set_gain(soapysdr_tx, channel, elements[index], element_ranges[index].min));
  }
  if(stream != nullptr) {
    keep(sdr.deactivate_stream(stream));
    sdr.close_stream(stream); // the driver powers the TX LO down here where it can
    stream = nullptr;
  }
  return first;
}

Result<void> Generator::off() {
  pause();
  on = false;
  if(!touched) {
    return {};
  }
  return settle(shut_down());
}

Result<void> Generator::settle(Result<void> done) {
  touched = !done.has_value();
  if(!done.has_value()) {
    done.error().message = "switching off failed: " + done.error().message + "; the output may still be on";
    stuck = true; // before fail(): the output must not read off in between
    fail(done.error().message);
  } else if(stuck.load()) {
    std::scoped_lock const lock{fault_mutex};
    fault_message.clear();
    stuck = false;
  }
  return done;
}

Result<void> Generator::calibrate(double bandwidth_hz) {
  pause();
  if(!is_on()) {
    return std::unexpected{Error{.code = Code::busy, .message = "soapy: switch the output on before calibrating it", .id = ""}};
  }
  auto done = sdr.write_setting(soapysdr_tx, channel, "CALIBRATE_TX", std::to_string(bandwidth_hz));
  launch();
  return done;
}

void Generator::pause() {
  if(thread.joinable()) {
    thread.request_stop();
    thread.join();
  }
}

Result<void> Generator::resume(double sample_rate) {
  if(!is_on()) {
    return {};
  }
  pause();
  if(!is_on()) {
    return {}; // the thread switched off before the join
  }
  auto set = set_rate(sample_rate); // NOLINT(bugprone-unused-return-value): nothing to report it to
  if(set.has_value() && tracking) {
    set = set_lo(); // the tracked LO stands a number of bins off the receiver's, so it moves with the rate
  }
  if(!set.has_value()) {
    fail(set.error().message);
    (void)off(); // NOLINT(bugprone-unused-return-value): the rate's error is the one to report
    return set;
  }
  load_source();
  launch();
  return {};
}

void Generator::launch() {
  thread = std::jthread{[this](std::stop_token const &stop) { run(stop); }};
}

void Generator::fail(std::string message) {
  std::scoped_lock const lock{fault_mutex};
  fault_message = std::move(message);
  faulted = true;
}

std::string Generator::fault() const {
  std::scoped_lock const lock{fault_mutex};
  return fault_message;
}

// The only user of the stream while it runs. It switches the output off itself when the stream dies: nothing else may call
// the device for a long time.
void Generator::run(std::stop_token const &stop) { // NOLINT(readability-function-cognitive-complexity): one loop, its end cases in order
  std::vector<std::complex<float>> block(block_size);
  auto progressed = std::chrono::steady_clock::now();
  // Says until when the device has something to send.
  auto origin = progressed;
  double written = 0;
  while(!stop.stop_requested()) {
    source.fill(block);
    std::size_t sent = 0;
    while(sent < block.size() && !stop.stop_requested()) {
      auto const now = std::chrono::steady_clock::now();
      if(written > 0 && now > origin + std::chrono::duration<double>(written / rate) + underrun_slack) {
        ++underrun_count;
        written = 0;
      }
      if(written >= rate) {
        written = 0; // a fresh origin every second: the two clocks drift apart
      }
      if(written == 0) {
        origin = now;
      }
      void const *const buffer = block.data() + sent;
      long const result = sdr.write_stream(stream, &buffer, block.size() - sent, write_timeout_us);
      if(result > 0) {
        sent += static_cast<std::size_t>(result);
        written += static_cast<double>(result);
        progressed = std::chrono::steady_clock::now();
        continue;
      }
      if(result == soapysdr_underflow) {
        ++underrun_count;
        continue;
      }
      if((result == 0 || result == soapysdr_timeout) && std::chrono::steady_clock::now() - progressed < stall_limit) {
        continue;
      }
      // Last: the output reads off only once the device is, and whoever reads that sees what this thread wrote.
      if(settle(shut_down()).has_value()) {
        fail(result == 0 || result == soapysdr_timeout ? std::string{"soapy: the TX stream takes no samples"}
                                                       : "soapy: writeStream failed with code " + std::to_string(result));
      }
      return;
    }
  }
}

} // namespace rfbench::plugins::soapy
