// The IQ recordings: record.start and record.stop on an open device, the frames handed to its recorder, the
// device.recording event, and the list and deletion of the recordings in the data directory.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

#include "rfbench/device/sigmf.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {

// The limit of a record.start that names none.
constexpr double default_record_seconds = 10;
// Far above any limit a disk takes; a larger one is a mistake.
constexpr double max_record_limit = 1e15;

std::filesystem::path recordings_directory() { return user_data_directory("recordings"); }

// The limit a record.start asks for, or why it is none.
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

// <serial or device id>_<yyyymmdd-hhmmss>, numbered when taken; safe as a file name on every system.
std::string recording_name(std::filesystem::path const &directory, std::string const &device) {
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
  std::string unused = name;
  std::error_code ignored;
  for(int number = 2; std::filesystem::exists(directory / (unused + std::string{device::sigmf_meta_extension}), ignored) ||
                      std::filesystem::exists(directory / (unused + std::string{device::sigmf_data_extension}), ignored);
      ++number) {
    unused = name + "_" + std::to_string(number);
  }
  return unused;
}

// One entry of recordings.list.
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
                 {"samples", recording->samples},
                 {"seconds", seconds},
                 {"bytes", recording->bytes},
                 {"gaps", gaps}});
  return listed;
}

} // namespace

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
    std::scoped_lock const lock{mutex};
    push_to_watchers(entry, recording_event(entry, status));
    if(status.active) {
      return;
    }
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
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if(found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      auto const &streams = entry.cache.schema.streams;
      auto const asked = params.find("stream");
      auto const stream = std::ranges::find_if(
          streams, [&](device::Stream const &one) { return one.kind == device::StreamKind::iq && (asked == params.end() || *asked == one.id); });
      RecordLimit limit;
      auto const why = limit_of(params, limit);
      if(!entry.controller.has_value() || *entry.controller != client) {
        answered = refuse(who, id, "not_controller", "recording needs control of the device", log);
      } else if(entry.recording) {
        answered = refuse(who, id, "busy", device_id + " is recording", log);
      } else if(why.has_value()) {
        answered = refuse(who, id, "bad_request", *why, log);
      } else if(stream == streams.end()) {
        answered = refuse(who, id, "unsupported", "the device delivers no IQ stream in its current mode", log);
      } else if(stream->channels.size() != 1) {
        answered = refuse(who, id, "unsupported", "recording takes one IQ channel; switch the device to one channel", log);
      } else {
        auto const directory = recordings_directory();
        auto const *const rate_parameter = device::find_tagged(entry.cache.schema.parameters, "iq.sample_rate");
        auto const *const rate = rate_parameter == nullptr ? nullptr : device::find_value(entry.cache.values, rate_parameter->id);
        Recorder::Setup setup{.directory = directory,
                              .name = recording_name(directory, entry.serial.empty() ? entry.id : entry.serial),
                              .stream = stream->id,
                              .hardware = entry.label,
                              .software = std::string{"rfbench "} + RFBENCH_VERSION,
                              .rate = rate == nullptr ? 0 : device::as_number(*rate).value_or(0),
                              .limit = limit};
        std::string const name = setup.name;
        auto started =
            Recorder::start(std::move(setup), RecorderOptions{}, [this, &entry](RecordStatus const &status) { on_recording(entry, status); });
        if(!started.has_value()) {
          answered = refuse(who, id, std::string{device::enum_name(started.error().code)}, started.error().message, log);
        } else {
          finished = std::exchange(entry.recorder, std::move(*started));
          entry.recording = true;
          entry.runner->watch(); // a recording keeps the device acquiring, watched or not
          answered = queue_answer(queue_of(who), client, id, nlohmann::json{{"name", name}}, log);
          push_to_watchers(entry, recording_event(entry, entry.recorder->status()));
          note = "recording " + name + " of " + entry.id + " started";
        }
      }
    }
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
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if(found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      if(!entry.controller.has_value() || *entry.controller != client) {
        answered = refuse(who, id, "not_controller", "recording needs control of the device", log);
      } else {
        if(entry.recording) {
          entry.recorder->stop("stopped"); // the writer ends; its last device.recording says so
        }
        answered = queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
      }
    }
  }
  write_answer(answered);
}

// The recorder of an entry whose runner is closed: taken out under the lock, ended and joined without it.
void DeviceManager::Impl::drop_recorder(DeviceEntry &entry) {
  std::shared_ptr<Recorder> gone;
  {
    std::scoped_lock const lock{mutex};
    gone = std::move(entry.recorder);
  }
}

// recordings.list reads every metadata file, so it runs on the worker pool.
void DeviceManager::Impl::do_recordings_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log) {
  post([this, who, id, log] {
    auto const directory = recordings_directory();
    nlohmann::json listed = nlohmann::json::array();
    for(auto const &name : device::list_recordings(directory)) {
      listed.push_back(listed_recording(directory, name));
    }
    {
      std::scoped_lock const lock{mutex};
      for(auto &one : listed) {
        one["recording"] = being_recorded(one["name"].get<std::string>());
      }
    }
    reply(who, id, nlohmann::json{{"recordings", std::move(listed)}}, log);
  });
}

// Whether a device writes the recording of this name; the mutex must be held.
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
    std::scoped_lock const lock{mutex};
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
