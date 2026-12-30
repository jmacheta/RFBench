#include <algorithm>
#include <cmath>
#include <iterator>
#include <system_error>
#include <variant>

#include "level_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::server {
namespace {

// K is rounded so that only a change that shows is told.
constexpr double offset_step_db = 0.01;

std::string text_value(device::Values const &values, std::string const &id) {
  auto const *const value = device::find_value(values, id);
  auto const *const text = value == nullptr ? nullptr : std::get_if<std::string>(value);
  return text == nullptr ? std::string{} : *text;
}

Answer import_level(std::string const &key, nlohmann::json const &params, LevelReceiver const &receiver, device::Values const &values) {
  auto const bytes = file_of(params.value("file", nlohmann::json()));
  if(!bytes.has_value()) {
    return refused("bad_request", "there is no file");
  }
  if(bytes->size() > max_file_bytes) {
    return refused("bad_request", "the calibration file is too large");
  }
  std::string text;
  std::ranges::transform(*bytes, std::back_inserter(text), [](std::byte byte) { return static_cast<char>(byte); });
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
    if(input.both) {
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

// The generator set by hand is ready.
Answer continue_run(std::shared_ptr<Job> const &run, ClientId const &client, nlohmann::json const &params) {
  auto const operation = params.find("operation");
  if(run == nullptr || run->client != client || operation == params.end() || *operation != run->operation) {
    return refused("bad_request", "there is no such calibration");
  }
  device::Lock const lock{run->mutex};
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

// A damaged one with its problem.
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

// Stored under the request's `to`; the old file goes.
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

// The request's "name".
std::expected<std::string, Refusal> level_name_of(nlohmann::json const &params) {
  auto const named = params.find("name");
  if(named == params.end() || !named->is_string() || !valid_level_name(named->get<std::string>())) {
    return refused("bad_request", "name is not 1-64 letters, digits, spaces, '_', '.' or '-'");
  }
  return named->get<std::string>();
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
  auto const *const reference = device::find_tagged(schema.parameters, "spectrum.ref_level");
  bool const calibrated = reference != nullptr && reference->unit != "dBFS"; // the device already reads a level
  if(stream == schema.streams.end() || rate == nullptr || center == nullptr || !writable(tune) || calibrated) {
    return std::nullopt;
  }
  out.stream = stream->id;
  out.tune = tune->id;
  out.center = center->id;
  out.rate = rate->id;
  if(auto const *const span = device::find_tagged(schema.parameters, "spectrum.span"); writable(span)) {
    out.span = span->id;
  }
  device::Parameter const *whole = nullptr;
  for(auto const &parameter : schema.parameters) {
    if(!device::receiver_prefix(parameter.id).empty()) {
      continue;
    }
    if(parameter.tag == "iq.antenna") {
      out.antenna = parameter.id;
    } else if(parameter.tag == "iq.gain" && writable(&parameter)) {
      whole = &parameter;
    } else if(parameter.tag == "iq.gain_element" && writable(&parameter) &&
              (parameter.type == device::Type::real || parameter.type == device::Type::integer)) {
      out.gains.push_back(parameter);
    }
  }
  if(whole != nullptr) {
    if(out.gains.empty()) {
      out.gains.push_back(*whole);
    } else {
      out.overall = whole->id;
    }
  }
  if(auto const *const select = device::find_tagged(schema.parameters, "iq.receiver"); select != nullptr) {
    out.select = *select;
  }
  return out;
}

std::string level_key(std::string const &serial, std::string const &address) { return serial.empty() ? address : serial; }

LevelInput level_input(LevelReceiver const &receiver, device::Values const &values) {
  LevelInput out{
      .receiver = receiver.select ? text_value(values, receiver.select->id) : "", .antenna = text_value(values, receiver.antenna), .gains = {}};
  if(receiver.select) {
    auto const &choices = receiver.select->choices;
    auto const chosen = std::ranges::find(choices, out.receiver, &device::Choice::id);
    out.both = chosen != choices.end() && chosen->tag_value == "both";
  }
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

// What layer 2 holds of the old levels starts anew.
void DeviceManager::Impl::activate_level(DeviceEntry &entry, std::shared_ptr<measure::LevelCalibration const> calibration) {
  entry.level = std::move(calibration);
  entry.level_status.clear();
  for(auto &[key, processor] : entry.measures) {
    processor.reset();
  }
  remember_level(level_key(entry.serial, entry.address), entry.level == nullptr ? std::string{} : entry.level->name);
  push_to_watchers(entry, level_event(entry));
}

// The one used last, when the device opens or enters its IQ mode.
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

// The samples stay as they are: K of each channel is given for the center and gains set now.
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

Answer DeviceManager::Impl::level_run(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  return level_start(client, entry, params);
}

Answer DeviceManager::Impl::level_continue(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  return continue_run(entry->job, client, params);
}

Answer DeviceManager::Impl::level_list(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  return nlohmann::json{{"calibrations", list_levels(level_key(entry->serial, entry->address))},
                        {"active", entry->level == nullptr ? nlohmann::json() : nlohmann::json(entry->level->name)}};
}

Answer DeviceManager::Impl::level_clear(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const & /*params*/) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  activate_level(*entry, nullptr);
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::level_import(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  auto const name = level_name_of(params);
  if(!name.has_value()) {
    return std::unexpected(name.error());
  }
  auto const receiver = LevelReceiver::of(entry->cache.schema);
  RFBENCH_ASSERT(receiver.has_value()); // of_receiver
  return import_level(level_key(entry->serial, entry->address), params, *receiver, entry->cache.values);
}

Answer DeviceManager::Impl::level_delete(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  auto const name = level_name_of(params);
  if(!name.has_value()) {
    return std::unexpected(name.error());
  }
  std::error_code failed_to; // a damaged file too
  if(!std::filesystem::remove(level_directory(level_key(entry->serial, entry->address)) / (*name + ".json"), failed_to)) {
    return refused("bad_request", "there is no level calibration " + *name);
  }
  if(entry->level != nullptr && entry->level->name == *name) {
    activate_level(*entry, nullptr);
  }
  return nlohmann::json::object();
}

Answer DeviceManager::Impl::level_load(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  auto const name = level_name_of(params);
  if(!name.has_value()) {
    return std::unexpected(name.error());
  }
  std::string const key = level_key(entry->serial, entry->address);
  auto read = read_level(key, *name);
  if(!read.has_value()) {
    return refused("bad_request", read.error());
  }
  auto summary = level_summary(*read);
  activate_level(*entry, std::make_shared<measure::LevelCalibration const>(std::move(*read)));
  return summary;
}

Answer DeviceManager::Impl::level_export(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  auto const name = level_name_of(params);
  if(!name.has_value()) {
    return std::unexpected(name.error());
  }
  std::string const key = level_key(entry->serial, entry->address);
  auto read = read_level(key, *name);
  if(!read.has_value()) {
    return refused("bad_request", read.error());
  }
  return file_reply(device::json_text(level_json(*read)));
}

Answer DeviceManager::Impl::level_rename(ClientId const & /*client*/, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->job != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  auto const name = level_name_of(params);
  if(!name.has_value()) {
    return std::unexpected(name.error());
  }
  std::string const key = level_key(entry->serial, entry->address);
  auto read = read_level(key, *name);
  if(!read.has_value()) {
    return refused("bad_request", read.error());
  }
  auto const renamed = rename_level(key, *read, params);
  if(renamed.has_value() && entry->level != nullptr && entry->level->name == *name) {
    activate_level(*entry, std::make_shared<measure::LevelCalibration const>(std::move(*read)));
  }
  return renamed;
}

} // namespace rfbench::server
