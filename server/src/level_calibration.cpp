// The level calibration's requests (calibration.level.*) and the correction of a receiver's dBFS frames, ahead of
// layer 2. The thread that measures a calibration is level_sequence.cpp.

#include <algorithm>
#include <cmath>
#include <iterator>
#include <mutex>
#include <system_error>
#include <variant>

#include "level_internal.hpp"

namespace rfbench::server {
namespace {

// The K of a frame's status is rounded so that only a change that shows is told.
constexpr double offset_step_db = 0.01;

std::string text_value(device::Values const &values, std::string const &id) {
  auto const *const value = device::find_value(values, id);
  auto const *const text = value == nullptr ? nullptr : std::get_if<std::string>(value);
  return text == nullptr ? std::string{} : *text;
}

bool writable(device::Parameter const *parameter) { return parameter != nullptr && parameter->access != device::Access::read; }

// The answer of calibration.level.import: the file or table of the request, stored under a name.
Answer import_level(std::string const &key, nlohmann::json const &params, LevelReceiver const &receiver, device::Values const &values) {
  auto const decoded = device::value_from_json(params.value("file", nlohmann::json()), device::Type::bytes);
  if(!decoded.has_value()) {
    return refused("bad_request", "there is no file");
  }
  auto const &bytes = std::get<device::Bytes>(*decoded);
  if(bytes.size() > max_file_bytes) {
    return refused("bad_request", "the calibration file is too large");
  }
  std::string text;
  std::ranges::transform(bytes, std::back_inserter(text), [](std::byte byte) { return static_cast<char>(byte); });
  measure::LevelCalibration calibration;
  if(text.starts_with('{')) {
    auto parsed = parse_level(text);
    if(!parsed.has_value()) {
      return refused("bad_request", parsed.error());
    }
    calibration = std::move(*parsed);
  } else {
    auto points = parse_level_csv(text);
    if(!points.has_value()) {
      return refused("bad_request", points.error());
    }
    // A table holds for the receiver, antenna and gains the device is set to now.
    auto input = level_input(receiver, values);
    if(input.receiver == "both") {
      return refused("bad_request", "set the receiver to one channel first");
    }
    calibration.source = "imported table";
    calibration.time = device::format_iso_utc(std::chrono::system_clock::now());
    calibration.curves.push_back({.receiver = std::move(input.receiver),
                                  .antenna = std::move(input.antenna),
                                  .reference = std::move(input.gains),
                                  .points = std::move(*points),
                                  .gains = {}});
  }
  calibration.name = params.at("name").get<std::string>(); // checked by the caller
  if(auto const written = write_level(key, calibration); !written.has_value()) {
    return refused("io_error", written.error());
  }
  return level_summary(calibration);
}

// The generator set by hand is ready: the waiting run goes on.
Answer continue_run(std::shared_ptr<CalibrationRun> const &run, ClientId const &client, nlohmann::json const &params) {
  auto const operation = params.find("operation");
  if(run == nullptr || run->client != client || operation == params.end() || *operation != run->operation) {
    return refused("bad_request", "there is no such calibration");
  }
  std::scoped_lock const lock{run->mutex};
  if(!run->prompting) {
    return refused("bad_request", "the calibration does not wait for the generator");
  }
  if(auto const level = params.find("level_dbm"); level != params.end()) {
    if(!level->is_number()) {
      return refused("bad_request", "level_dbm is not a number");
    }
    run->answered_level_dbm = level->get<double>();
  }
  run->prompting = false;
  run->changed.notify_all();
  return nlohmann::json::object();
}

// Every stored calibration of a receiver, a damaged one with its problem.
nlohmann::json list_levels(std::string const &key) {
  nlohmann::json list = nlohmann::json::array();
  std::error_code missing;
  std::vector<std::string> names;
  for(auto const &file : std::filesystem::directory_iterator{level_directory(key), missing}) {
    if(file.path().extension() == ".json") {
      names.push_back(file.path().stem().string());
    }
  }
  std::ranges::sort(names);
  for(auto const &name : names) {
    auto const read = read_level(key, name);
    list.push_back(read.has_value() ? level_summary(*read) : nlohmann::json{{"name", name}, {"problem", read.error()}});
  }
  return list;
}

// Stores a calibration under the request's `to` and removes the old file.
Answer rename_level(std::string const &key, measure::LevelCalibration &calibration, nlohmann::json const &params) {
  auto const renamed = params.find("to");
  if(renamed == params.end() || !renamed->is_string() || !valid_level_name(renamed->get<std::string>())) {
    return refused("bad_request", "to is not a name");
  }
  std::error_code failed_to;
  if(std::filesystem::exists(level_directory(key) / (renamed->get<std::string>() + ".json"), failed_to)) {
    return refused("bad_request", "there is already a calibration " + renamed->get<std::string>());
  }
  auto const old = level_directory(key) / (calibration.name + ".json");
  calibration.name = renamed->get<std::string>();
  if(auto const written = write_level(key, calibration); !written.has_value()) {
    return refused("io_error", written.error());
  }
  std::filesystem::remove(old, failed_to);
  return nlohmann::json::object();
}

} // namespace

std::optional<LevelReceiver> LevelReceiver::of(device::Schema const &schema) {
  LevelReceiver out;
  auto const stream =
      std::ranges::find_if(schema.streams, [](device::Stream const &one) { return one.kind == device::StreamKind::iq && one.source.empty(); });
  auto const *const center = device::find_tagged(schema.parameters, "iq.center");
  auto const *const rate = device::find_tagged(schema.parameters, "iq.sample_rate");
  auto const *const sweep = device::find_tagged(schema.parameters, "spectrum.center");
  auto const *const tune = writable(sweep) ? sweep : center;
  if(stream == schema.streams.end() || rate == nullptr || center == nullptr || !writable(tune)) {
    return std::nullopt;
  }
  out.stream = stream->id;
  out.tune = tune->id;
  out.center = center->id;
  out.rate = rate->id;
  if(auto const *const span = device::find_tagged(schema.parameters, "spectrum.span"); writable(span)) {
    out.span = span->id;
  }
  // Gains carry no tag: `gain` is the whole chain, `gain.<element>` its parts.
  auto const *const whole = device::find_parameter(schema.parameters, "gain");
  for(auto const &parameter : schema.parameters) {
    if(parameter.id.starts_with("gain.") && writable(&parameter) &&
       (parameter.type == device::Type::real || parameter.type == device::Type::integer)) {
      out.gains.push_back(parameter);
    }
  }
  if(writable(whole)) {
    if(out.gains.empty()) {
      out.gains.push_back(*whole);
    } else {
      out.overall = whole->id;
    }
  }
  return out;
}

std::string level_key(std::string const &serial, std::string const &address) { return serial.empty() ? address : serial; }

LevelInput level_input(LevelReceiver const &receiver, device::Values const &values) {
  LevelInput out{.receiver = text_value(values, "receiver"), .antenna = text_value(values, "antenna"), .gains = {}};
  for(auto const &gain : receiver.gains) {
    auto const *const value = device::find_value(values, gain.id);
    if(auto const number = value == nullptr ? std::nullopt : device::as_number(*value); number.has_value()) {
      out.gains[gain.id] = *number;
    }
  }
  return out;
}

nlohmann::json DeviceManager::Impl::level_event(DeviceEntry const &entry) {
  nlohmann::json streams = nlohmann::json::object();
  for(auto const &[stream, channels] : entry.level_status) {
    nlohmann::json list = nlohmann::json::array();
    for(auto const &channel : channels) {
      nlohmann::json one{{"channel", channel.id}, {"covered", channel.covered}};
      if(channel.covered) {
        one["offset_db"] = channel.offset_db;
      } else {
        one["why"] = channel.why;
      }
      list.push_back(std::move(one));
    }
    streams[stream] = std::move(list);
  }
  return event("calibration.level", {{"device", entry.id},
                                     {"calibration", entry.level == nullptr ? nlohmann::json() : level_summary(*entry.level)},
                                     {"streams", std::move(streams)}});
}

// Makes a calibration (or none) the device's and tells the watchers; what layer 2 holds of the old levels starts anew.
void DeviceManager::Impl::activate_level(DeviceEntry &entry, std::shared_ptr<measure::LevelCalibration const> calibration) {
  entry.level = std::move(calibration);
  entry.level_status.clear();
  for(auto &[key, processor] : entry.measures) {
    processor.reset();
  }
  remember_level(level_key(entry.serial, entry.address), entry.level == nullptr ? std::string{} : entry.level->name);
  push_to_watchers(entry, level_event(entry));
}

// The calibration used last, once the device is a receiver: when it opens or enters its IQ mode.
void DeviceManager::Impl::autoload_level(DeviceEntry &entry) {
  if(entry.level != nullptr || !LevelReceiver::of(entry.cache.schema).has_value()) {
    return;
  }
  std::string const key = level_key(entry.serial, entry.address);
  std::string const name = last_level(key);
  if(name.empty()) {
    return;
  }
  auto read = read_level(key, name);
  if(!read.has_value()) {
    logging::server_log(device::Level::warning, entry.id + ": the level calibration " + name + " is not loaded: " + read.error());
    return;
  }
  entry.level = std::make_shared<measure::LevelCalibration const>(std::move(*read));
  push_to_watchers(entry, level_event(entry));
}

// What a recording says of its levels: the samples stay as they are, K of each channel is given for the center and gains set now.
nlohmann::json DeviceManager::Impl::level_of_recording(DeviceEntry const &entry, device::Stream const &stream) {
  if(entry.level == nullptr) {
    return nullptr;
  }
  device::Frame probe;
  probe.provenance = entry.cache.values;
  for(auto const &channel : stream.channels) {
    probe.channels.push_back({.id = channel, .unit = "dBFS", .data = std::vector<float>{0}});
  }
  auto const status = measure::apply_level(probe, entry.cache.schema, *entry.level);
  auto offsets = nlohmann::json::array();
  for(auto const &channel : status) {
    offsets.push_back(channel.covered ? nlohmann::json(channel.offset_db) : nlohmann::json(nullptr));
  }
  return {{"calibration", entry.level->name}, {"offsets_db", std::move(offsets)}};
}

std::shared_ptr<device::Frame const> DeviceManager::Impl::level_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame) {
  if(entry.level == nullptr || std::ranges::none_of(frame->channels, [](device::Channel const &one) { return one.unit == "dBFS"; })) {
    return frame;
  }
  auto corrected = std::make_shared<device::Frame>(*frame);
  auto status = measure::apply_level(*corrected, entry.cache.schema, *entry.level);
  for(auto &channel : status) {
    channel.offset_db = std::round(channel.offset_db / offset_step_db) * offset_step_db;
  }
  if(auto &held = entry.level_status[frame->stream]; held != status) {
    held = std::move(status);
    push_to_watchers(entry, level_event(entry));
  }
  return corrected;
}

// The calibration requests of one receiver; the mutex is held.
Answer DeviceManager::Impl::level_request(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, std::string const &method,
                                          nlohmann::json const &params) {
  auto const receiver = LevelReceiver::of(entry->cache.schema);
  if(!receiver.has_value()) {
    return refused("unsupported", entry->id + " has no IQ stream with a center it can tune");
  }
  if(method == "calibration.level.continue") {
    return continue_run(entry->calibrating, client, params);
  }
  std::string const key = level_key(entry->serial, entry->address);
  if(method == "calibration.level.list") {
    return nlohmann::json{{"calibrations", list_levels(key)},
                          {"active", entry->level == nullptr ? nlohmann::json() : nlohmann::json(entry->level->name)}};
  }
  if(entry->calibrating != nullptr) {
    return refused("busy", entry->id + " is being calibrated");
  }
  if(method == "calibration.level.run") {
    return level_start(client, entry, params);
  }
  if(method == "calibration.level.clear") {
    activate_level(*entry, nullptr);
    return nlohmann::json::object();
  }
  auto const named = params.find("name");
  if(named == params.end() || !named->is_string() || !valid_level_name(named->get<std::string>())) {
    return refused("bad_request", "name is not 1-64 letters, digits, spaces, '_', '.' or '-'");
  }
  auto const name = named->get<std::string>();
  bool const active = entry->level != nullptr && entry->level->name == name;
  if(method == "calibration.level.import") {
    return import_level(key, params, *receiver, entry->cache.values);
  }
  std::error_code failed_to;
  if(method == "calibration.level.delete") { // a damaged file too
    if(!std::filesystem::remove(level_directory(key) / (name + ".json"), failed_to)) {
      return refused("bad_request", "there is no level calibration " + name);
    }
    if(active) {
      activate_level(*entry, nullptr);
    }
    return nlohmann::json::object();
  }
  auto read = read_level(key, name);
  if(!read.has_value()) {
    return refused("bad_request", read.error());
  }
  if(method == "calibration.level.load") {
    auto summary = level_summary(*read);
    activate_level(*entry, std::make_shared<measure::LevelCalibration const>(std::move(*read)));
    return summary;
  }
  if(method == "calibration.level.export") {
    std::string const text = level_json(*read).dump();
    device::Bytes bytes;
    std::ranges::transform(text, std::back_inserter(bytes), [](char byte) { return static_cast<std::byte>(byte); });
    return nlohmann::json{{"file", device::to_json(device::Value{std::move(bytes)})}};
  }
  // calibration.level.rename
  auto const renamed = rename_level(key, *read, params);
  if(renamed.has_value() && active) {
    activate_level(*entry, std::make_shared<measure::LevelCalibration const>(std::move(*read)));
  }
  return renamed;
}

// ponytail: the files are read and written under the manager mutex, small and rare; on the worker pool if not
void DeviceManager::Impl::do_level(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                   std::string const &method, // NOLINT(bugprone-easily-swappable-parameters)
                                   std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    std::erase_if(calibrations, [](auto const &held) { return held.first->finished.load(); });
    answered = answer(
        who, id,
        [&]() -> Answer {
          auto const found = find_entry(device_id);
          if(!found.has_value()) {
            return std::unexpected(found.error());
          }
          return level_request(client, *found, method, params);
        }(),
        log);
  }
  write_answer(answered);
}

} // namespace rfbench::server
