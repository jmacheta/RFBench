#include "file_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <ranges>
#include <thread>
#include <utility>

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::file {

using namespace rfbench::device;
using std::views::enumerate;

namespace {

static_assert(std::endian::native == std::endian::little, "the samples are read as they lie in the file, little endian");

constexpr std::uint64_t min_block = 4096;
constexpr std::uint64_t max_block = std::uint64_t{1} << 20U;
constexpr double blocks_per_second = 50;
// Enough for a few updates of the computed spectrum.
constexpr double single_seconds = 0.1;
constexpr auto position_period = std::chrono::milliseconds{250};
constexpr auto wait_slice = std::chrono::milliseconds{10};
constexpr float int16_full_scale = 32768.0F;
constexpr float int8_full_scale = 128.0F;
// A playback that fell further behind goes on from now instead of delivering a burst.
constexpr auto max_lag = std::chrono::milliseconds{200};

Parameter value_of_file(std::string_view id, std::string_view label, Type type, std::string unit, std::string description) {
  Parameter parameter = read_only(param(id, label, type, std::move(unit)), std::move(description));
  parameter.group = "recording";
  return parameter;
}

Parameter playback(Parameter parameter, std::string description) {
  parameter.group = "playback";
  return described(std::move(parameter), std::move(description));
}

} // namespace

FileDevice::FileDevice(SigmfRecording opened, std::string const &name, std::ifstream file)
    : recording(std::move(opened)), label("Recording " + name), data(std::move(file)) {
  auto const &captures = recording.info.captures;
  starts = {0};
  for(std::size_t segment = 1; segment < captures.size(); ++segment) {
    auto const &before = captures[segment - 1];
    starts.push_back(starts.back() + (static_cast<double>(captures[segment].sample_start - before.sample_start) / before.rate));
  }
  static_cast<void>(follow_segment());
  settings_sequence = 1;
}

Result<std::unique_ptr<Device>> make_file_device(SigmfRecording recording, std::string const &name) {
  std::ifstream data{recording.data, std::ios::binary};
  if(recording.samples == 0) {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "file: the recording holds no samples", .id = ""});
  }
  if(!data.is_open()) {
    return std::unexpected(Error{.code = Code::io_error, .message = "file: the data file cannot be opened", .id = ""});
  }
  return std::make_unique<FileDevice>(std::move(recording), name, std::move(data));
}

Schema FileDevice::schema() {
  Schema schema{};
  schema.device_label = label;
  schema.groups = {Group{.id = "playback", .label = "Playback", .parent = ""}, Group{.id = "recording", .label = "Recording", .parent = ""}};

  Parameter center_parameter = value_of_file("iq.center", "Center", Type::real, "Hz", "Center frequency the samples were received at.");
  center_parameter.tag = "iq.center";
  center_parameter.shapes_data = true;
  Parameter rate_parameter = value_of_file("iq.sample_rate", "Sample rate", Type::real, "Hz", "Samples per second of the recording.");
  rate_parameter.tag = "iq.sample_rate";
  rate_parameter.shapes_data = true;

  Parameter position_parameter = playback(param("position", "Position", Type::real, "s"), "Where playback stands, from the start of the file.");
  position_parameter.ranges = {{0, time_of(recording.samples), 0}};
  Parameter continuous_parameter =
      playback(param("continuous", "Continuous", Type::boolean), "Plays the recording; when off it plays only when armed.");
  continuous_parameter.tag = "spectrum.continuous";

  schema.parameters = {center_parameter,
                       rate_parameter,
                       position_parameter,
                       playback(param("loop", "Loop", Type::boolean), "Starts over at the end instead of stopping."),
                       continuous_parameter,
                       value_of_file("recording.length", "Length", Type::real, "s", "Duration of the samples in the file."),
                       value_of_file("recording.device", "Recorded from", Type::text, "", "The device the recording names."),
                       value_of_file("recording.date", "Recorded at", Type::text, "", "When the recording began, UTC."),
                       value_of_file("recording.datatype", "Sample format", Type::text, "", "The SigMF datatype of the data file.")};

  Action single{};
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "Plays the next tenth of a second.";
  single.tag = "spectrum.single_sweep";
  single.group = "playback";
  schema.actions = {single};

  Stream samples{};
  samples.id = "rx";
  samples.label = "Recording";
  samples.kind = StreamKind::iq;
  samples.channels = {Id{"rx[1]"}};
  if(recording.info.channels > 1) {
    Parameter choice = playback(param("receiver", "Receiver", Type::choice), "The recorded channel that is played, or all of them.");
    choice.shapes_data = true;
    choice.tag = "iq.receiver";
    std::string all;
    for(std::size_t channel = 0; channel < recording.info.channels; ++channel) {
      std::string const number = std::to_string(channel + 1);
      choice.choices.push_back(Choice{.id = "rx" + number, .label = "RX" + number, .tag_value = ""});
      all += (channel == 0 ? "RX" : " + RX") + number;
    }
    choice.choices.push_back(Choice{.id = "both", .label = all, .tag_value = "both"});
    schema.parameters.insert(schema.parameters.begin() + 2, std::move(choice));

    Stream &stream = samples;
    stream.channels.clear();
    for(auto const &[slot, channel] : enumerate(played())) {
      stream.channels.emplace_back("rx[" + std::to_string(slot + 1) + "]");
      std::string const &named = recording.info.labels[channel];
      stream.channel_labels.push_back(named.empty() ? "RX" + std::to_string(channel + 1) : named);
    }
  }
  schema.streams = {samples};
  return schema;
}

std::vector<std::size_t> FileDevice::played() const {
  std::vector<std::size_t> channels;
  for(std::size_t channel = 0; channel < recording.info.channels; ++channel) {
    if(receiver == "both" || receiver == "rx" + std::to_string(channel + 1)) {
      channels.push_back(channel);
    }
  }
  return channels;
}

Values FileDevice::all_values() const {
  auto const &first = recording.info.captures.front();
  Values values{{"iq.center", Value{center}},
                {"iq.sample_rate", Value{rate}},
                {"position", Value{time_of(position)}},
                {"loop", Value{loop}},
                {"continuous", Value{continuous}},
                {"recording.length", Value{time_of(recording.samples)}},
                {"recording.device", Value{recording.info.hardware}},
                {"recording.date", Value{first.datetime}},
                {"recording.datatype", Value{recording.info.datatype}}};
  if(recording.info.channels > 1) {
    values.emplace_back("receiver", Value{receiver});
  }
  return values;
}

std::size_t FileDevice::segment_of(std::uint64_t sample) const {
  auto const &captures = recording.info.captures;
  auto const after = std::ranges::upper_bound(captures, sample, {}, &SigmfSegment::sample_start);
  return static_cast<std::size_t>(after - captures.begin()) - 1; // the first starts at 0
}

std::uint64_t FileDevice::segment_end(std::size_t segment) const {
  auto const &captures = recording.info.captures;
  return segment + 1 < captures.size() ? std::min(captures[segment + 1].sample_start, recording.samples) : recording.samples;
}

double FileDevice::time_of(std::uint64_t sample) const {
  std::size_t const segment = segment_of(sample);
  auto const &capture = recording.info.captures[segment];
  return starts[segment] + (static_cast<double>(sample - capture.sample_start) / capture.rate);
}

std::uint64_t FileDevice::sample_at(double seconds) const {
  auto const after = std::ranges::upper_bound(starts, seconds);
  auto const segment = static_cast<std::size_t>(std::max(after - starts.begin() - 1, std::ptrdiff_t{0}));
  auto const &capture = recording.info.captures[segment];
  double const into = std::max(0.0, std::round((seconds - starts[segment]) * capture.rate));
  return std::min(capture.sample_start + static_cast<std::uint64_t>(std::min(into, static_cast<double>(recording.samples))), recording.samples);
}

Values FileDevice::follow_segment() {
  auto const &capture = recording.info.captures[segment_of(std::min(position, recording.samples - 1))];
  if(capture.center == center && capture.rate == rate) {
    return {};
  }
  center = capture.center;
  rate = capture.rate;
  ++settings_sequence;
  return {{"iq.center", Value{center}}, {"iq.sample_rate", Value{rate}}};
}

Result<Values> FileDevice::read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) {
  Values all = all_values();
  if(ids.empty()) {
    return all;
  }
  Values values;
  for(Id const &id : ids) {
    auto const *const value = find_value(all, id);
    if(value == nullptr) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "file: unknown parameter", .id = id});
    }
    values.emplace_back(id, *value);
  }
  return values;
}

void FileDevice::correct_position(std::vector<WriteResult> &results) const {
  Value const held{time_of(position)};
  for(auto &result : results) {
    if(result.id == "position" && result.outcome != Outcome::rejected && !same_value(result.value, held)) {
      result.outcome = Outcome::coerced;
      result.value = held;
    }
  }
}

Result<WriteReport> FileDevice::write(Values const &changes, [[maybe_unused]] Progress &progress) {
  Schema const now = schema();
  Values const before = all_values();
  WriteReport report{};
  for(auto const &[id, value] : changes) {
    if(auto const why = check_change(now.parameters, id, value); why.has_value()) {
      auto const *const held = find_value(before, id);
      report.results.push_back(WriteResult{.id = id, .outcome = Outcome::rejected, .value = held == nullptr ? Value{} : *held, .message = *why});
      continue;
    }
    WriteResult result{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
    if(id == "position") {
      double const wanted = as_number(value).value_or(0);
      double const length = time_of(recording.samples);
      seek(sample_at(std::clamp(wanted, 0.0, length)));
      single_left = 0;
      result.outcome = wanted < 0 || wanted > length ? Outcome::coerced : Outcome::applied;
      result.value = Value{time_of(position)};
    } else if(id == "receiver") {
      auto const &wanted = std::get<std::string>(value);
      if(wanted != receiver) {
        receiver = wanted;
        ++settings_sequence;
        report.schema_changed = true; // other channels
      }
    } else if(id == "loop") {
      loop = std::get<bool>(value);
    } else {
      continuous = std::get<bool>(value);
      if(continuous && position >= recording.samples) {
        seek(0); // Run at the end plays it again
      }
    }
    report.results.push_back(std::move(result));
  }
  correct_position(report.results); // Run at the end moves it
  static_cast<void>(follow_segment());
  for(auto &[id, value] : all_values()) {
    if(auto const *const old = find_value(before, id); old == nullptr || !same_value(*old, value)) {
      report.changed.emplace_back(id, std::move(value));
    }
  }
  reported_position = position;
  report.settings_sequence = settings_sequence;
  return report;
}

Result<Values> FileDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) {
  if(action != "single_sweep") {
    return std::unexpected(Error{.code = Code::unsupported, .message = "file: unknown action", .id = action});
  }
  if(position >= recording.samples) {
    seek(0);
  }
  single_left = static_cast<std::uint64_t>(std::ceil(recording.info.captures[segment_of(position)].rate * single_seconds));
  return Values{};
}

std::optional<std::vector<std::complex<float>>> FileDevice::read_samples(std::size_t count) {
  std::string const &type = recording.info.datatype;
  std::size_t const bytes = sigmf_sample_bytes(type) * recording.info.channels;
  std::vector<char> raw(count * bytes);
  data.clear();
  data.seekg(static_cast<std::streamoff>(position * bytes));
  if(!data.read(raw.data(), static_cast<std::streamsize>(raw.size()))) {
    return std::nullopt;
  }
  std::vector<std::complex<float>> samples(count * recording.info.channels);
  auto *const out = reinterpret_cast<float *>(samples.data()); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): complex is two floats
  if(type == "cf32_le") {
    std::memcpy(out, raw.data(), raw.size());
  } else if(type == "ci16_le") {
    for(std::size_t index = 0; index < 2 * samples.size(); ++index) {
      std::int16_t value = 0;
      std::memcpy(&value, &raw[2 * index], sizeof(value));
      out[index] = static_cast<float>(value) / int16_full_scale;
    }
  } else {
    bool const offset = type == "cu8"; // unsigned around 128
    for(std::size_t index = 0; index < 2 * samples.size(); ++index) {
      int const value = offset ? static_cast<std::uint8_t>(raw[index]) - 128 : static_cast<std::int8_t>(raw[index]);
      out[index] = static_cast<float>(value) / int8_full_scale;
    }
  }
  return samples;
}

void FileDevice::add_channels(Frame &frame, std::vector<std::complex<float>> samples) const {
  std::size_t const channels = recording.info.channels;
  RFBENCH_ASSERT(channels > 0 && samples.size() % channels == 0);
  if(channels == 1) {
    frame.channels.push_back(Channel{.id = "rx[1]", .unit = "", .data = std::move(samples)});
    return;
  }
  frame.provenance.emplace_back("receiver", Value{receiver});
  for(auto const &[slot, channel] : enumerate(played())) {
    std::vector<std::complex<float>> one(samples.size() / channels);
    for(std::size_t index = 0; index < one.size(); ++index) {
      one[index] = samples[(index * channels) + channel];
    }
    frame.channels.push_back(Channel{.id = "rx[" + std::to_string(slot + 1) + "]", .unit = "", .data = std::move(one)});
  }
}

void FileDevice::seek(std::uint64_t sample) {
  jumped = jumped || sample != position;
  position = sample;
}

bool FileDevice::start_over(Sink &sink) {
  if(loop) {
    seek(0);
    return true;
  }
  continuous = false;
  single_left = 0;
  reported_position = position;
  sink.changed({{"continuous", Value{false}}, {"position", Value{time_of(position)}}}, settings_sequence);
  return false;
}

StopReason FileDevice::wait_until_due(Sink &sink) const {
  for(;;) {
    if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
      return stop;
    }
    auto const left = due - std::chrono::steady_clock::now();
    if(left <= std::chrono::steady_clock::duration::zero()) {
      return StopReason::none;
    }
    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(left, wait_slice));
  }
}

Result<void> FileDevice::acquire(Sink &sink) {
  auto const cancelled = [] { return std::unexpected(Error{.code = Code::cancelled, .message = "file: acquire was ended by close", .id = ""}); };
  for(;;) {
    if(StopReason const stop = wait_until_due(sink); stop != StopReason::none) {
      if(position != reported_position) {
        report_position(sink);
      }
      return stop == StopReason::close ? Result<void>{cancelled()} : Result<void>{};
    }
    if(!continuous && single_left == 0) {
      return {}; // stopped: the runner calls again after a second, or after a write or an action
    }
    if(position >= recording.samples && !start_over(sink)) {
      return {};
    }
    if(Values changed = follow_segment(); !changed.empty()) {
      sink.changed(std::move(changed), settings_sequence);
    }
    std::size_t const segment = segment_of(position);
    auto const &capture = recording.info.captures[segment];
    std::uint64_t count = std::clamp(static_cast<std::uint64_t>(rate / blocks_per_second), min_block, max_block / recording.info.channels);
    count = std::min(count, segment_end(segment) - position);
    if(!continuous) {
      count = std::min(count, single_left);
    }
    auto samples = read_samples(static_cast<std::size_t>(count));
    if(!samples.has_value()) {
      return std::unexpected(Error{.code = Code::io_error, .message = "file: the data file cannot be read", .id = ""});
    }
    double const seconds = static_cast<double>(count) / rate;
    // Stream time counts the lost samples, so a gap is a jump of x.
    double const start = time_of(position) + ((static_cast<double>(capture.global_index) - static_cast<double>(capture.sample_start)) / capture.rate);
    Frame frame{};
    frame.stream = "rx";
    frame.settings_sequence = settings_sequence;
    frame.x = Axis{.points = Grid{.start = start, .stop = start + seconds, .count = static_cast<std::uint32_t>(count)}, .unit = "s"};
    frame.time_start = std::chrono::system_clock::now();
    frame.time = frame.time_start + std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::duration<double>(seconds));
    frame.gap = std::exchange(jumped, false) || (capture.gap && position == capture.sample_start);
    frame.provenance = {{"iq.center", Value{center}}, {"iq.sample_rate", Value{rate}}};
    add_channels(frame, std::move(*samples));

    auto const now = std::chrono::steady_clock::now();
    if(due < now - max_lag) {
      due = now;
    }
    due += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
    position += count;
    single_left -= std::min(single_left, count);
    sink.frame(std::move(frame));
    if(now >= next_position || (!continuous && single_left == 0)) {
      next_position = now + position_period;
      report_position(sink);
    }
  }
}

void FileDevice::report_position(Sink &sink) {
  reported_position = position;
  sink.changed({{"position", Value{time_of(position)}}}, settings_sequence);
}

} // namespace rfbench::plugins::file
