#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "jobs_internal.hpp"
#include "rfbench/device/sigmf.hpp"
#include "rfbench/transport/contract.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {

// for a record.start that names none
constexpr double default_record_seconds = 10;
// Far above any limit a disk takes; a larger one is a mistake.
constexpr double max_record_limit = 1e15;

std::filesystem::path recordings_directory() { return user_data_directory("recordings"); }

// Or why it is none.
std::optional<std::string> limit_of(nlohmann::json const &params, RecordLimit &limit) {
  auto const seconds = params.find("seconds");
  auto const bytes = params.find("bytes");
  if(seconds != params.end() && bytes != params.end()) {
    return "give seconds or bytes, not both";
  }
  auto const usable = [](nlohmann::json const &value) {
    return value.is_number() && value.get<double>() > 0 && value.get<double>() <= max_record_limit;
  };
  if(bytes != params.end()) {
    if(!usable(*bytes) || bytes->get<double>() < 8) {
      return "bytes is not a number of at least one sample";
    }
    limit.bytes = static_cast<std::uint64_t>(bytes->get<double>());
    return std::nullopt;
  }
  if(seconds != params.end() && !usable(*seconds)) {
    return "seconds is not a positive number";
  }
  limit.seconds = seconds != params.end() ? seconds->get<double>() : default_record_seconds;
  return std::nullopt;
}

nlohmann::json listed_recording(std::filesystem::path const &directory, std::string const &name) {
  nlohmann::json listed{{"name", name}, {"address", device::recording_address(name)}};
  auto const recording = device::read_recording(directory, name);
  if(!recording.has_value()) {
    listed["error"] = recording.error().message;
    return listed;
  }
  auto const &captures = recording->info.captures;
  double seconds = 0;
  std::uint64_t gaps = 0;
  for(auto const [index, capture] : enumerate(captures)) {
    auto const next = static_cast<std::size_t>(index) + 1;
    std::uint64_t const end = next < captures.size() ? std::min(captures[next].sample_start, recording->samples) : recording->samples;
    seconds += end > capture.sample_start ? static_cast<double>(end - capture.sample_start) / capture.rate : 0;
    gaps += capture.gap ? 1U : 0U;
  }
  listed.update({{"device", recording->info.hardware},
                 {"datetime", captures.front().datetime},
                 {"center", captures.front().center},
                 {"sample_rate", captures.front().rate},
                 {"datatype", recording->info.datatype},
                 {"channels", recording->info.channels},
                 {"samples", recording->samples},
                 {"seconds", seconds},
                 {"bytes", recording->bytes},
                 {"gaps", gaps}});
  return listed;
}

} // namespace

// <serial or device id>_<yyyymmdd-hhmmss>, numbered when taken; safe as a file name on every system.
std::string unused_file_name(std::filesystem::path const &directory, std::string const &device, std::initializer_list<std::string_view> extensions) {
  std::string name;
  for(char const character : device.substr(0, 64)) {
    bool const plain = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
                       character == '-' || character == '_';
    name += plain ? character : '-';
  }
  name += '_';
  for(char const character : device::format_iso_utc(std::chrono::system_clock::now()).substr(0, 19)) {
    if(character != '-' && character != ':') {
      name += character == 'T' ? '-' : character;
    }
  }
  auto const taken = [&](std::string const &candidate) {
    std::error_code ignored;
    return std::ranges::any_of(extensions, [&](std::string_view extension) {
      return std::filesystem::exists(device::recording_path(directory, candidate, extension), ignored);
    });
  };
  std::string unused = name;
  for(int number = 2; taken(unused); ++number) {
    unused = name + "_" + std::to_string(number);
  }
  return unused;
}

nlohmann::json DeviceManager::Impl::recording_event(DeviceEntry const &entry, RecordStatus const &status) {
  nlohmann::json params{{"device", entry.id},        {"name", status.name}, {"active", status.active}, {"bytes", status.bytes},
                        {"seconds", status.seconds}, {"gaps", status.gaps}, {"reason", status.reason}};
  if(status.limit.bytes > 0) {
    params["limit_bytes"] = status.limit.bytes;
  } else {
    params["limit_seconds"] = status.limit.seconds;
  }
  return event("device.recording", std::move(params));
}

// On the recorder's thread: every period, and once when the recording ended, which gives up its watch.
void DeviceManager::Impl::on_recording(DeviceEntry &entry, RecordStatus const &status) {
  {
    device::Lock const lock{mutex};
    push_to_watchers(entry, recording_event(entry, status));
    if(status.active) {
      return;
    }
    RFBENCH_ASSERT(entry.recording && entry.runner != nullptr);
    entry.recording = false;
    entry.runner->unwatch();
  }
  logging::server_log(device::Level::info,
                      "recording " + status.name + " of " + entry.id + " ended, " + std::to_string(status.bytes) + " bytes: " + status.reason);
}

void DeviceManager::Impl::do_record_start(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                          std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  std::shared_ptr<Recorder> finished; // the last recording's, joined after the lock is released
  std::string note;
  {
    device::Lock const lock{mutex};
    answered = [&]() RFBENCH_REQUIRES(mutex) -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry &entry = **found;
      if(entry.recording) {
        return refuse(who, id, "busy", device_id + " is recording", log);
      }
      if(entry.job != nullptr) {
        return refuse(who, id, "busy", device_id + " is in use by a " + entry.job->kind, log);
      }
      RecordLimit limit;
      if(auto const why = limit_of(params, limit); why.has_value()) {
        return refuse(who, id, "bad_request", *why, log);
      }
      auto const &streams = entry.cache.schema.streams;
      auto const asked = params.find("stream");
      auto const stream = std::ranges::find_if(
          streams, [&](device::Stream const &one) { return one.kind == device::StreamKind::iq && (asked == params.end() || *asked == one.id); });
      if(stream == streams.end()) {
        return refuse(who, id, "unsupported", "the device delivers no IQ stream in its current mode", log);
      }
      if(stream->channels.empty()) {
        return refuse(who, id, "unsupported", "the IQ stream carries no channel", log);
      }
      if(!recordable(entry.cache.schema)) {
        return refuse(who, id, "unsupported", "the device replays a recording", log);
      }
      auto const directory = recordings_directory();
      auto const *const rate_parameter = device::find_tagged(entry.cache.schema.parameters, "iq.sample_rate");
      auto const *const value = rate_parameter == nullptr ? nullptr : device::find_value(entry.cache.values, rate_parameter->id);
      double const rate = value == nullptr ? 0 : device::as_number(*value).value_or(0);
      if(!std::isfinite(rate) || rate <= 0) {
        return refuse(who, id, "unsupported", "the device states no sample rate", log);
      }
      Recorder::Setup setup{.directory = directory,
                            .name = unused_file_name(directory, entry.serial.empty() ? entry.id : entry.serial,
                                                     {device::sigmf_meta_extension, device::sigmf_data_extension}),
                            .stream = stream->id,
                            .hardware = entry.label,
                            .software = std::string{"rfbench "} + RFBENCH_VERSION,
                            .rate = rate,
                            .level = level_of_recording(entry, *stream),
                            .limit = limit,
                            .channels = stream->channels.size(),
                            .channel_labels = stream->channel_labels};
      std::string const name = setup.name;
      auto started =
          Recorder::start(std::move(setup), RecorderOptions{}, [this, &entry](RecordStatus const &status) { on_recording(entry, status); });
      if(!started.has_value()) {
        return refuse(who, id, std::string{device::enum_name(started.error().code)}, started.error().message, log);
      }
      finished = std::exchange(entry.recorder, std::move(*started));
      entry.recording = true;
      entry.runner->watch(); // a recording keeps the device acquiring, watched or not
      auto const queued = queue_answer(queue_of(who), client, id, nlohmann::json{{"name", name}}, log);
      push_to_watchers(entry, recording_event(entry, entry.recorder->status()));
      note = "recording " + name + " of " + entry.id + " started";
      return queued;
    }();
  }
  if(!note.empty()) {
    logging::server_log(device::Level::info, note);
  }
  write_answer(answered);
}

void DeviceManager::Impl::do_record_stop(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                         std::string const &device_id, RequestLog const &log) {
  QueuedAnswer answered;
  {
    device::Lock const lock{mutex};
    answered = [&]() RFBENCH_REQUIRES(mutex) -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry const &entry = **found;
      if(entry.recording) {
        entry.recorder->stop("stopped"); // the writer's last device.recording says so
      }
      return queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
    }();
  }
  write_answer(answered);
}

// Taken out under the lock, ended and joined without it.
void DeviceManager::Impl::drop_recorder(DeviceEntry &entry) {
  std::shared_ptr<Recorder> gone;
  {
    device::Lock const lock{mutex};
    gone = std::move(entry.recorder);
  }
}

// Reads every metadata file, so it runs on the worker pool.
void DeviceManager::Impl::do_recordings_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log) {
  post([this, who, id, log] {
    auto const directory = recordings_directory();
    nlohmann::json listed = nlohmann::json::array();
    for(auto const &name : device::list_recordings(directory)) {
      listed.push_back(listed_recording(directory, name));
    }
    {
      device::Lock const lock{mutex};
      for(auto &one : listed) {
        one["recording"] = being_recorded(one["name"].get<std::string>());
      }
    }
    reply(who, id, nlohmann::json{{"recordings", std::move(listed)}}, log);
  });
}

bool DeviceManager::Impl::being_recorded(std::string const &name) const {
  return std::ranges::any_of(devices, [&](auto const &held) { return held.second->recording && held.second->recorder->name() == name; });
}

// recordings.delete: both files, never of a recording being written or open as a device.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request id and params, as every handler takes them
void DeviceManager::Impl::do_recordings_delete(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params,
                                               RequestLog const &log) {
  auto const given = params.find("name");
  std::string const name = given != params.end() && given->is_string() ? given->get<std::string>() : std::string{};
  auto const directory = recordings_directory();
  auto const meta = device::recording_path(directory, name, device::sigmf_meta_extension);
  std::error_code failed;
  if(!device::is_safe_file_name(name) || !std::filesystem::is_regular_file(meta, failed)) {
    reply_error(who, id, "bad_request", "there is no recording of that name", "", log);
    return;
  }
  std::string refused;
  {
    device::Lock const lock{mutex};
    bool const open = std::ranges::any_of(devices, [&](auto const &held) {
      auto const address = device::parse_address(held.second->address);
      return !held.second->dead && address.has_value() && address->plugin == "file" && address->locator == name;
    });
    if(being_recorded(name)) {
      refused = name + " is being recorded";
    } else if(open) {
      refused = name + " is open as a device; close it first";
    } else {
      std::filesystem::remove(device::recording_path(directory, name, device::sigmf_data_extension), failed);
      if(!failed) {
        std::filesystem::remove(meta, failed);
      }
    }
  }
  if(!refused.empty()) {
    reply_error(who, id, "busy", refused, "", log);
  } else if(failed) {
    reply_error(who, id, "io_error", "the recording cannot be deleted: " + failed.message(), "", log);
  } else {
    reply(who, id, nlohmann::json::object(), log);
  }
}

} // namespace rfbench::server
