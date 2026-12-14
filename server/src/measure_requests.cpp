// Layer 2 in the server (doc/measurement.md, doc/protocol.md#layer-2): measure.set and measure.reset keep one
// measure::Processor per client and stream, and the frame fan-out sends a client with settings its own processed frame.

#include <array>
#include <complex>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {
namespace {

constexpr std::uint32_t default_average_count = 10;
constexpr double default_excursion = 6;

// The protocol names of the trace modes and marker kinds.
constexpr std::array<std::pair<std::string_view, measure::TraceMode>, 4> trace_modes{{
    {"clear_write", measure::TraceMode::clear_write},
    {"average", measure::TraceMode::average},
    {"max_hold", measure::TraceMode::max_hold},
    {"min_hold", measure::TraceMode::min_hold},
}};
constexpr std::array<std::pair<std::string_view, measure::MarkerKind>, 8> marker_kinds{{
    {"x", measure::MarkerKind::x},
    {"peak", measure::MarkerKind::peak},
    {"min", measure::MarkerKind::min},
    {"next_peak", measure::MarkerKind::next_peak},
    {"peak_left", measure::MarkerKind::peak_left},
    {"peak_right", measure::MarkerKind::peak_right},
    {"ndb", measure::MarkerKind::ndb},
    {"noise", measure::MarkerKind::noise},
}};

/**
 * Looks a protocol name up in a table.
 *
 * @param table the names and their values
 * @param name the name
 *
 * @return the value, or nullopt for a name the table does not hold
 */
template <typename Value, std::size_t N>
std::optional<Value> lookup(std::array<std::pair<std::string_view, Value>, N> const &table, std::string_view name) {
  auto const found = std::ranges::find(table, name, &std::pair<std::string_view, Value>::first);
  return found == table.end() ? std::nullopt : std::optional<Value>{found->second};
}

/**
 * The name of a trace mode.
 *
 * @param mode the mode
 *
 * @return its protocol name
 */
std::string mode_name(measure::TraceMode mode) {
  auto const *const found = std::ranges::find(trace_modes, mode, &std::pair<std::string_view, measure::TraceMode>::second);
  return std::string{found == trace_modes.end() ? std::string_view{"clear_write"} : found->first};
}

/**
 * Reads an optional string field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the string goes; untouched when the field is absent
 *
 * @return false when the field is there but not a string
 */
bool read_string(nlohmann::json const &object, char const *key, std::string &out) {
  auto const found = object.find(key);
  if (found == object.end()) {
    return true;
  }
  if (!found->is_string()) {
    return false;
  }
  out = found->get<std::string>();
  return true;
}

/**
 * Reads an optional number field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the number goes; untouched when the field is absent
 *
 * @return false when the field is there but not a number
 */
bool read_number(nlohmann::json const &object, char const *key, double &out) {
  auto const found = object.find(key);
  if (found == object.end()) {
    return true;
  }
  if (!found->is_number()) {
    return false;
  }
  out = found->get<double>();
  return true;
}

/**
 * Reads an optional boolean field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the value goes; untouched when the field is absent
 *
 * @return false when the field is there but not a boolean
 */
bool read_bool(nlohmann::json const &object, char const *key, bool &out) {
  auto const found = object.find(key);
  if (found == object.end()) {
    return true;
  }
  if (!found->is_boolean()) {
    return false;
  }
  out = found->get<bool>();
  return true;
}

/**
 * One marker of measure.set.
 *
 * @param json the marker object
 * @param why the reason when it is refused
 *
 * @return the marker, or nullopt with why set
 */
std::optional<measure::MarkerSpec> parse_marker(nlohmann::json const &json, std::string &why) {
  measure::MarkerSpec marker;
  std::string kind;
  if (!json.is_object() || !read_string(json, "id", marker.id) || !read_string(json, "kind", kind) ||
      !read_string(json, "channel", marker.channel) || !read_string(json, "trace", marker.trace) ||
      !read_string(json, "of", marker.of) || !read_string(json, "reference", marker.reference) ||
      !read_number(json, "x", marker.x) || !read_number(json, "db", marker.db) ||
      !read_bool(json, "track", marker.track)) {
    why = "a marker is not an object of the fields of doc/protocol.md#layer-2";
    return std::nullopt;
  }
  auto const found = lookup(marker_kinds, kind);
  if (!found.has_value()) {
    why = "marker " + marker.id + ": kind is not x, peak, min, next_peak, peak_left, peak_right, ndb or noise";
    return std::nullopt;
  }
  marker.kind = found.value();
  if ((marker.kind == measure::MarkerKind::x || marker.kind == measure::MarkerKind::noise) && !json.contains("x")) {
    why = "marker " + marker.id + ": an x or noise marker needs x";
    return std::nullopt;
  }
  return marker;
}

/**
 * The settings of a measure.set request.
 *
 * @param params the request's params
 * @param why the reason when they are refused
 *
 * @return the settings, or nullopt with why set
 */
std::optional<measure::Settings> parse_settings(nlohmann::json const &params, std::string &why) {
  measure::Settings settings{.trace_mode = measure::TraceMode::clear_write, .average_count = default_average_count,
                             .markers = {}, .excursion = default_excursion, .memory_math = {}};
  std::string mode = "clear_write";
  std::optional<measure::TraceMode> trace_mode;
  if (read_string(params, "trace_mode", mode)) {
    trace_mode = lookup(trace_modes, mode);
  }
  if (!trace_mode.has_value()) {
    why = "trace_mode is not clear_write, average, max_hold or min_hold";
    return std::nullopt;
  }
  settings.trace_mode = trace_mode.value();
  if (auto const count = params.find("average_count"); count != params.end()) {
    if (!count->is_number_integer() || count->get<std::int64_t>() < 0 || count->get<std::int64_t>() > UINT32_MAX) {
      why = "average_count is not within 2-10000";
      return std::nullopt;
    }
    settings.average_count = count->get<std::uint32_t>();
  }
  if (!read_number(params, "excursion", settings.excursion)) {
    why = "excursion is not a number of at least 0";
    return std::nullopt;
  }
  if (auto const math = params.find("memory_math"); math != params.end() && !math->is_null()) {
    // None is absent or null (doc/protocol.md#layer-2); an empty string is another value and is refused.
    if (!math->is_string() || math->get<std::string>().empty()) {
      why = "memory_math is not MEM1, MEM2, MEM3, MEM4 or none";
      return std::nullopt;
    }
    settings.memory_math = math->get<std::string>();
  }
  auto const markers = params.find("markers");
  if (markers == params.end()) {
    return settings;
  }
  if (!markers->is_array()) {
    why = "markers is not an array";
    return std::nullopt;
  }
  for (auto const &json : *markers) {
    auto marker = parse_marker(json, why);
    if (!marker.has_value()) {
      return std::nullopt;
    }
    settings.markers.push_back(std::move(marker.value()));
  }
  return settings;
}

/**
 * The JSON of one marker readout (doc/protocol.md#layer-2).
 *
 * @param readout the readout
 *
 * @return the object
 */
nlohmann::json readout_json(measure::Readout const &readout) {
  nlohmann::json out{{"id", readout.id}, {"channel", readout.channel}, {"found", readout.found},
                     {"unit", readout.unit}, {"warnings", readout.warnings}};
  if (!readout.trace.empty()) {
    out["trace"] = readout.trace;
  }
  if (!readout.found) {
    return out;
  }
  out["x"] = readout.x;
  if (readout.y.has_value()) {
    out["y"] = readout.y.value();
  } else if (readout.value.has_value()) {
    out["y"] = nlohmann::json{{"re", readout.value->real()}, {"im", readout.value->imag()}};
  }
  for (auto const &[key, field] : {std::pair{"dx", &readout.dx}, std::pair{"dy", &readout.dy},
                                   std::pair{"left", &readout.left}, std::pair{"right", &readout.right},
                                   std::pair{"noise", &readout.noise}}) {
    if (field->has_value()) {
      out[key] = field->value();
    }
  }
  if (readout.left.has_value() && readout.right.has_value()) {
    out["bandwidth"] = readout.right.value() - readout.left.value();
  }
  return out;
}

/**
 * The header field `measure` of a processed frame.
 *
 * @param settings the client's settings
 * @param result the processor's result
 *
 * @return {"measure": {...}}
 */
nlohmann::json measure_header(measure::Settings const &settings, measure::Result const &result) {
  nlohmann::json markers = nlohmann::json::array();
  for (auto const &readout : result.markers) {
    markers.push_back(readout_json(readout));
  }
  nlohmann::json body{{"trace_mode", mode_name(settings.trace_mode)},
                      {"average_count", settings.average_count},
                      {"count", result.count},
                      {"sweeps", result.sweeps},
                      {"markers", std::move(markers)}};
  if (!result.device_trace_mode.empty()) {
    body["device_trace_mode"] = result.device_trace_mode;
  }
  if (!result.memory_math.empty()) {
    body["memory_math"] = nlohmann::json{{"slot", result.memory_math}, {"reason", result.memory_math_reason}};
  }
  return nlohmann::json{{"measure", std::move(body)}};
}

/**
 * The trace stream a layer-2 request names.
 *
 * @param schema the device's schema
 * @param params the request's params
 *
 * @return the stream, or nullptr when the request names none of kind trace
 */
device::Stream const *trace_stream(device::Schema const &schema, nlohmann::json const &params) {
  auto const name = params.find("stream");
  if (name == params.end() || !name->is_string()) {
    return nullptr;
  }
  auto const found = std::ranges::find(schema.streams, name->get<std::string>(), &device::Stream::id);
  return found == schema.streams.end() || found->kind != device::StreamKind::trace ? nullptr : &*found;
}

/**
 * The bytes of a memory file from the request's params.
 *
 * @param params the request's params
 * @param why the reason when the file is missing or not the protocol's base64
 *
 * @return the bytes, or nullopt with why set
 */
std::optional<device::Bytes> file_bytes(nlohmann::json const &params, std::string &why) {
  auto const file = params.find("file");
  if (file == params.end()) {
    why = "file is missing";
    return std::nullopt;
  }
  auto const decoded = device::value_from_json(*file, device::Type::bytes);
  if (!decoded.has_value()) {
    why = decoded.error().message;
    return std::nullopt;
  }
  return std::get<device::Bytes>(decoded.value());
}

/**
 * The slot a memory method names.
 *
 * @param params the request's params
 * @param slot_name the slot's name, for the refusal messages
 * @param why the reason when it is refused
 *
 * @return the slot index 0..3, or nullopt with why set
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): slot_name and why are different outputs; a wrapper type adds noise
std::optional<std::size_t> read_slot(nlohmann::json const &params, std::string &slot_name, std::string &why) {
  auto const slot = params.find("slot");
  if (slot == params.end() || !slot->is_string()) {
    why = "slot is not MEM1, MEM2, MEM3 or MEM4";
    return std::nullopt;
  }
  slot_name = slot->get<std::string>();
  auto const index = measure::Memory::slot_of(slot_name);
  if (!index.has_value()) {
    why = "slot is not MEM1, MEM2, MEM3 or MEM4";
    return std::nullopt;
  }
  return index;
}

/**
 * The frame message bytes as the protocol's Bytes value, and back.
 *
 * @param text the bytes
 *
 * @return the value
 */
device::Bytes to_bytes(std::string const &text) {
  device::Bytes out(text.size());
  for (auto [index, character] : enumerate(text)) {
    out[static_cast<std::size_t>(index)] = static_cast<std::byte>(character);
  }
  return out;
}

/**
 * The protocol's Bytes value as frame message bytes.
 *
 * @param bytes the value
 *
 * @return the bytes
 */
std::string to_string(device::Bytes const &bytes) {
  std::string out(bytes.size(), '\0');
  for (auto [index, byte] : enumerate(bytes)) {
    out[static_cast<std::size_t>(index)] = static_cast<char>(byte);
  }
  return out;
}

/**
 * The file of a memory slot: the frame encoding of its frame with the slot's trace mode in the measure header.
 *
 * @param slot the slot
 * @param device the device id the header carries
 *
 * @return the file bytes, or nullopt when the slot is empty
 */
std::optional<std::string> memory_file(measure::Memory::Slot const &slot, std::string const &device) {
  if (slot.frame == nullptr) {
    return std::nullopt;
  }
  return device::encode_frame(*slot.frame, device, nlohmann::json{{"measure", {{"trace_mode", mode_name(slot.mode)}}}});
}

/**
 * The answer's file of a slot, or the reason when the slot is empty.
 *
 * @param file the slot's file, or nullopt
 * @param slot_name the slot's name, for the reason
 * @param why the reason when the slot is empty
 *
 * @return {"file": {"base64": ...}}, or an empty object with why set
 */
nlohmann::json file_answer(std::optional<std::string> const &file, std::string const &slot_name, std::string &why) {
  if (!file.has_value()) {
    why = "memory " + slot_name + " holds no trace";
    return nlohmann::json::object();
  }
  return nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file.value())})}};
}

/**
 * The trace mode a memory file's header carries.
 *
 * @param bytes the file
 * @param why the reason when the header holds no mode or one that is not a name
 *
 * @return the mode, clear_write when the header carries none
 */
std::optional<measure::TraceMode> file_mode(std::string const &bytes, std::string &why) {
  if (bytes.size() < 4) {
    why = "the file is not a frame message";
    return std::nullopt;
  }
  std::uint32_t length = 0;
  for (auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  if (!header.is_object()) {
    why = "the file is not a frame message";
    return std::nullopt;
  }
  auto const measure = header.find("measure");
  if (measure == header.end() || !measure->is_object()) {
    return measure::TraceMode::clear_write;
  }
  auto const mode = measure->find("trace_mode");
  if (mode == measure->end() || !mode->is_string()) {
    why = "the file's trace_mode is not a trace mode";
    return std::nullopt;
  }
  auto const found = lookup(trace_modes, mode->get<std::string>());
  if (!found.has_value()) {
    why = "the file's trace_mode is not a trace mode";
    return std::nullopt;
  }
  return found;
}

/**
 * The reason a memory file does not fit the stream, or nullopt when it does.
 *
 * @param file the frame the file holds
 * @param stream the stream the request names
 * @param last the device's last frame on that stream, or nullptr when it has none
 *
 * @return the reason, or nullopt
 */
std::optional<std::string> check_memory_file(device::Frame const &file, device::Stream const &stream,
                                             device::Frame const *last) {
  if (file.stream != stream.id) {
    return "the file's stream is not " + stream.id;
  }
  if (file.y.has_value()) {
    return "the file's frame is 2-D";
  }
  if (file.channels.size() != stream.channels.size()) {
    return "the file's channels do not match the stream's";
  }
  for (auto [index, channel] : enumerate(file.channels)) {
    if (channel.id != stream.channels[static_cast<std::size_t>(index)]) {
      return "the file's channels do not match the stream's";
    }
  }
  if (last != nullptr) {
    if (last->channels.size() != file.channels.size()) {
      return "the file's channels do not match the stream's";
    }
    for (auto [index, channel] : enumerate(file.channels)) {
      auto const &raw = last->channels[static_cast<std::size_t>(index)];
      bool const complex_file = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
      bool const complex_raw = std::holds_alternative<std::vector<std::complex<float>>>(raw.data);
      if (channel.unit != raw.unit || complex_file != complex_raw) {
        return "the file's channels do not match the stream's";
      }
    }
  }
  return std::nullopt;
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive measure handler; extracting it risks changing the answer order
void DeviceManager::Impl::do_measure(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): method and device are different protocol fields; a wrapper type adds noise
                                     std::string const &method, std::string const &device_id,
                                     nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if (found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else if (auto const *stream = trace_stream(found->second->cache.schema, params); stream == nullptr) {
      answered = refuse(who, id, "bad_request", "stream names no trace stream of " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      auto const key = std::pair{client, stream->id};
      std::string why;
      nlohmann::json result = nlohmann::json::object();
      if (method == "measure.reset") {
        if (auto const held = entry.measures.find(key); held != entry.measures.end()) {
          held->second.reset();
        }
      } else if (method == "measure.store" || method == "measure.clear" || method == "measure.save" ||
                 method == "measure.load") {
        std::string slot_name;
        auto const slot = read_slot(params, slot_name, why);
        if (slot.has_value()) {
          auto &memory = entry.memories[key];
          if (method == "measure.store") {
            if (memory.last.frame == nullptr) {
              why = "no frame yet";
            } else {
              memory.slots[slot.value()] = memory.last;
              result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
            }
          } else if (method == "measure.clear") {
            memory.slots[slot.value()] = measure::Memory::Slot{};
          } else if (method == "measure.save") {
            result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
          } else { // measure.load
            auto const bytes = file_bytes(params, why);
            if (bytes.has_value()) {
              auto const text = to_string(bytes.value());
              auto decoded = device::decode_frame(text);
              auto const last = entry.last_frames.find(stream->id);
              device::Frame const *last_frame =
                  last == entry.last_frames.end() ? nullptr : last->second.get();
              if (!decoded.has_value()) {
                why = decoded.error().message;
              } else if (auto const fit = check_memory_file(decoded.value().second, *stream, last_frame);
                         fit.has_value()) {
                why = fit.value();
              } else if (auto const mode = file_mode(text, why); mode.has_value()) {
                memory.slots[slot.value()] = measure::Memory::Slot{
                    .frame = std::make_shared<device::Frame>(std::move(decoded.value().second)),
                    .mode = mode.value()};
                result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
              }
            }
          }
        }
      } else if (auto settings = parse_settings(params, why); settings.has_value()) {
        if (auto refused = measure::check(settings.value(), stream->channels); refused.has_value()) {
          why = std::move(refused.value());
        } else if (!measure::active(settings.value())) {
          entry.measures.erase(key);
        } else if (auto const held = entry.measures.find(key); held != entry.measures.end()) {
          held->second.configure(std::move(settings.value()));
        } else {
          entry.measures.emplace(key, measure::Processor{std::move(settings.value())});
        }
      }
      answered = why.empty() ? queue_answer(queue_of(who), client, id, std::move(result), log)
                             : refuse(who, id, "bad_request", why, log);
    }
  }
  write_answer(answered);
}

void DeviceManager::Impl::drop_measures(DeviceEntry &entry, ClientId const &client) {
  std::erase_if(entry.measures, [&client](auto const &held) { return held.first.first == client; });
  std::erase_if(entry.memories, [&client](auto const &held) { return held.first.first == client; });
}

// The client's own processed frame, or null when it has no processor on the stream or the frame is not used; the
// client's memory records the last frame layer 2 processed for it, before the trace math.
// ponytail: processing and encoding per client under the manager mutex; share results of equal settings if many clients
EncodedFrame DeviceManager::Impl::measured_frame(DeviceEntry &entry, ClientId const &client,
                                                 std::shared_ptr<device::Frame const> const &frame,
                                                 measure::Memory &memory) {
  auto const held = entry.measures.find(std::pair{client, frame->stream});
  if (held == entry.measures.end()) {
    memory.last = measure::Memory::Slot{.frame = frame, .mode = measure::TraceMode::clear_write};
    return nullptr;
  }
  auto const result =
      held->second.process(frame, entry.cache.schema, entry.cache.settings_sequence, &memory);
  if (!result.has_value()) {
    memory.last = measure::Memory::Slot{.frame = frame, .mode = measure::TraceMode::clear_write};
    return nullptr;
  }
  memory.last = held->second.last_processed();
  return std::make_shared<std::string const>(
      device::encode_frame(*result->frame, entry.id, measure_header(held->second.settings(), result.value())));
}

} // namespace rfbench::server
