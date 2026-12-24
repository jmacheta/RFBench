// The writer of a SigMF recording: the queue, the capture segments at gaps and settings changes, the limits and the
// metadata, renewed while it runs so that a recording survives the server.

#include "recorder.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <system_error>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/sigmf.hpp"

namespace rfbench::server {
namespace {

static_assert(std::endian::native == std::endian::little, "the samples are written as they lie in memory, as cf32_le");

constexpr std::size_t sample_bytes = sizeof(std::complex<float>);
constexpr auto rename_retry = std::chrono::milliseconds{50};
constexpr double max_lost_samples = 1e15; // a larger jump of x is no loss

using Samples = std::vector<std::complex<float>>;

// Whether the frame carries `channels` IQ channels of one length.
bool carries(device::Frame const &frame, std::size_t channels) {
  if(channels == 0 || frame.channels.size() != channels) {
    return false;
  }
  auto const *const first = std::get_if<Samples>(&frame.channels.front().data);
  return first != nullptr && std::ranges::all_of(frame.channels, [first](device::Channel const &channel) {
           auto const *const samples = std::get_if<Samples>(&channel.data);
           return samples != nullptr && samples->size() == first->size();
         });
}

// The first `count` instants of all channels: channel 1, channel 2, ... then the next instant.
void interleave(device::Frame const &frame, std::size_t count, Samples &out) {
  std::size_t const channels = frame.channels.size();
  out.resize(count * channels);
  for(std::size_t channel = 0; channel < channels; ++channel) {
    auto const &samples = std::get<Samples>(frame.channels[channel].data);
    for(std::size_t index = 0; index < count; ++index) {
      out[(index * channels) + channel] = samples[index];
    }
  }
}

std::filesystem::path file_of(Recorder::Setup const &setup, std::string_view extension) {
  return setup.directory / (setup.name + std::string{extension});
}

// The number a frame was taken under, by the tag of its parameter.
std::optional<double> tagged_number(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = device::find_tagged(schema.parameters, tag);
  auto const *const value = parameter == nullptr ? nullptr : device::find_value(frame.provenance, parameter->id);
  return value == nullptr ? std::nullopt : device::as_number(*value);
}

std::size_t size_of(device::Frame const &frame) {
  std::size_t bytes = 0;
  for(auto const &channel : frame.channels) {
    bytes += std::visit([](auto const &values) { return values.size() * sizeof(values[0]); }, channel.data);
  }
  return bytes;
}

} // namespace

device::Result<std::unique_ptr<Recorder>> Recorder::start(Setup setup, RecorderOptions options, Report report) {
  if(options.free_space == nullptr) {
    options.free_space = [](std::filesystem::path const &directory) -> std::uint64_t {
      std::error_code failed;
      auto const space = std::filesystem::space(directory, failed);
      return failed ? 0 : space.available;
    };
  }
  double const needed = setup.limit.bytes > 0 ? static_cast<double>(setup.limit.bytes)
                                              : setup.limit.seconds * setup.rate * static_cast<double>(sample_bytes * setup.channels);
  std::uint64_t const available = options.free_space(setup.directory);
  if(needed + static_cast<double>(options.disk_reserve) > static_cast<double>(available)) {
    return std::unexpected(device::Error{.code = device::Code::io_error,
                                         .message = "not enough free disk space: the limit needs " + std::to_string(std::llround(needed / 1e6)) +
                                                    " MB, " + std::to_string(available / 1000000) + " MB are free and " +
                                                    std::to_string(options.disk_reserve / 1000000) + " MB stay reserved",
                                         .id = ""});
  }
  std::unique_ptr<Recorder> recorder{new Recorder{std::move(setup), std::move(options), std::move(report)}};
  recorder->data.open(file_of(recorder->setup, device::sigmf_data_extension), std::ios::binary | std::ios::trunc);
  if(!recorder->data.is_open() || !recorder->write_meta(false)) {
    return std::unexpected(device::Error{.code = device::Code::io_error, .message = "the recording's files cannot be created", .id = ""});
  }
  recorder->writer = std::jthread{[&self = *recorder] { self.run(); }};
  return recorder;
}

Recorder::Recorder(Setup recording, RecorderOptions bounds, Report on_report)
    : setup(std::move(recording)), options(std::move(bounds)), report(std::move(on_report)), first_rate(setup.rate) {
  state.name = setup.name;
  state.limit = setup.limit;
}

Recorder::~Recorder() {
  stop("stopped");
  if(writer.joinable()) {
    writer.join();
  }
}

void Recorder::push(std::shared_ptr<device::Frame const> frame, std::shared_ptr<device::Schema const> schema) {
  std::size_t const bytes = size_of(*frame);
  {
    std::scoped_lock const lock{mutex};
    // A dropped frame leaves a jump in the frame sequence, which the writer records as a gap.
    if(!stop_reason.empty() || !state.active || queued_bytes + bytes > options.queue_bytes) {
      return;
    }
    queued_bytes += bytes;
    queue.push_back(Block{.frame = std::move(frame), .schema = std::move(schema)});
  }
  condition.notify_one();
}

void Recorder::stop(std::string reason) {
  {
    std::scoped_lock const lock{mutex};
    if(stop_reason.empty()) {
      stop_reason = std::move(reason);
    }
  }
  condition.notify_one();
}

RecordStatus Recorder::status() const {
  std::scoped_lock const lock{mutex};
  return state;
}

void Recorder::run() {
  std::string reason;
  auto next_report = std::chrono::steady_clock::now();
  while(reason.empty()) {
    Block block;
    {
      std::unique_lock lock{mutex};
      condition.wait_until(lock, next_report, [this] { return !queue.empty() || !stop_reason.empty(); });
      if(!queue.empty()) {
        block = std::move(queue.front());
        queue.pop_front();
        queued_bytes -= size_of(*block.frame);
      } else {
        reason = stop_reason;
      }
    }
    if(block.frame != nullptr) {
      reason = write(block);
    }
    if(reason.empty() && std::chrono::steady_clock::now() >= next_report) {
      next_report = std::chrono::steady_clock::now() + options.period;
      data.flush(); // the metadata never names samples the file has not got
      if(meta_stale) {
        meta_stale = !write_meta(false);
      }
      if(options.free_space(setup.directory) < options.disk_reserve) {
        reason = "the free disk space reached the reserve";
      } else {
        report(status());
      }
    }
  }
  data.close();
  if(data.fail() && reason != "writing the data failed") {
    reason = "writing the data failed";
  }
  // A reader of the old file can hold up the rename on Windows; a few tries outlast it.
  for(int attempt = 0; attempt < 20 && !write_meta(true); ++attempt) {
    std::this_thread::sleep_for(rename_retry);
  }
  {
    std::scoped_lock const lock{mutex};
    state.active = false;
    state.reason = reason;
    queue.clear();
    queued_bytes = 0;
  }
  report(status());
}

std::string Recorder::write(Block const &block) {
  device::Frame const &frame = *block.frame;
  if(!carries(frame, setup.channels)) {
    return "the stream's channels changed";
  }
  auto const &samples_in = std::get<Samples>(frame.channels.front().data);
  std::size_t const instant_bytes = sample_bytes * setup.channels;
  auto const frame_rate = tagged_number(frame, *block.schema, "iq.sample_rate");
  if(!frame_rate.has_value() || !(*frame_rate > 0)) {
    return "the frames say no sample rate";
  }
  double const frame_center = tagged_number(frame, *block.schema, "iq.center").value_or(0);
  auto const *const grid = std::get_if<device::Grid>(&frame.x.points);

  bool const first = captures.empty();
  bool const changed = !first && (frame.settings_sequence != settings_sequence || *frame_rate != rate || frame_center != center);
  std::uint64_t missing = 0;
  if(!first && !changed && grid != nullptr) {
    double const jump = std::round((grid->start - next_x) * rate);
    missing = jump > 0 && jump < max_lost_samples ? static_cast<std::uint64_t>(jump) : 0;
  }
  bool const gap = frame.gap || missing > 0 || (!first && frame.sequence != last_sequence + 1);
  last_sequence = frame.sequence;
  settings_sequence = frame.settings_sequence;
  rate = *frame_rate;
  center = frame_center;
  next_x = grid != nullptr ? grid->stop : 0;
  lost += missing;

  // What the limit leaves of this frame.
  std::uint64_t const limit_samples = setup.limit.bytes / instant_bytes; // 0 when the limit is in seconds
  double const left = setup.limit.bytes > 0 ? static_cast<double>(limit_samples - samples) : std::round((setup.limit.seconds - seconds) * rate);
  auto const count = static_cast<std::size_t>(std::clamp(left, 0.0, static_cast<double>(samples_in.size())));
  if(count == 0) {
    return "the limit was reached";
  }
  if(first || changed || gap) {
    if(captures.size() >= options.max_captures) {
      return "too many gaps and settings changes";
    }
    add_capture(frame, gap);
  }
  Samples const *out = &samples_in;
  if(setup.channels > 1) {
    interleave(frame, count, interleaved);
    out = &interleaved;
  }
  data.write(reinterpret_cast<char const *>(out->data()), // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): the file holds the bytes
             static_cast<std::streamsize>(count * instant_bytes));
  if(!data.good()) {
    return "writing the data failed";
  }
  samples += count;
  seconds += static_cast<double>(count) / rate;
  {
    std::scoped_lock const lock{mutex};
    state.bytes = samples * instant_bytes;
    state.seconds = seconds;
    state.gaps = gaps;
  }
  bool const full = setup.limit.bytes > 0 ? samples >= limit_samples : std::round((setup.limit.seconds - seconds) * rate) <= 0;
  return full ? "the limit was reached" : "";
}

void Recorder::add_capture(device::Frame const &frame, bool gap) {
  if(captures.empty()) {
    first_rate = rate;
  }
  gaps += gap ? 1 : 0;
  nlohmann::json capture{{"core:sample_start", samples},
                         {"core:global_index", samples + lost},
                         {"core:datetime", device::format_iso_utc(frame.time_start)},
                         {"core:frequency", center},
                         {"rfbench:settings", device::to_json(frame.provenance)}};
  if(rate != first_rate) {
    capture["rfbench:sample_rate"] = rate;
  }
  if(gap) {
    capture["rfbench:gap"] = true;
  }
  captures.push_back(std::move(capture));
  meta_stale = true;
}

bool Recorder::write_meta(bool complete) {
  nlohmann::json global{{"core:datatype", "cf32_le"},
                        {"core:version", "1.2.6"},
                        {"core:num_channels", setup.channels},
                        {"core:hw", setup.hardware},
                        {"core:recorder", setup.software},
                        {"core:extensions", nlohmann::json::array({{{"name", "rfbench"}, {"version", "1.0.0"}, {"optional", true}}})},
                        {"rfbench:complete", complete}};
  if(!setup.level.is_null()) {
    global["rfbench:level"] = setup.level;
  }
  if(setup.channels > 1 && setup.channel_labels.size() == setup.channels) {
    auto &channels = global["rfbench:channels"];
    for(auto const &label : setup.channel_labels) {
      channels.push_back({{"label", label}});
    }
  }
  if(first_rate > 0) {
    global["core:sample_rate"] = first_rate;
  }
  nlohmann::json const meta{{"global", std::move(global)}, {"captures", captures}, {"annotations", nlohmann::json::array()}};
  auto const target = file_of(setup, device::sigmf_meta_extension);
  auto temporary = target;
  temporary += ".tmp";
  {
    std::ofstream file{temporary, std::ios::binary | std::ios::trunc};
    file << meta.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    file.close();
    if(file.fail()) {
      return false;
    }
  }
  std::error_code failed;
  std::filesystem::rename(temporary, target, failed);
  return !failed;
}

} // namespace rfbench::server
