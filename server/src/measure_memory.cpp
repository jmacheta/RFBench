// The memory slots: measure.store, clear, save and load, and a slot's file, one frame message.

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

bool is_complex(device::Channel const &channel) { return std::holds_alternative<std::vector<std::complex<float>>>(channel.data); }

// The slot a memory method names: its index 0..3 and its name for the refusals.
struct SlotName {
  std::size_t index;
  std::string name;
};

Parsed<SlotName> read_slot(nlohmann::json const &params) {
  auto const slot = params.find("slot");
  if(slot != params.end() && slot->is_string()) {
    auto name = slot->get<std::string>();
    if(auto const index = measure::Memory::slot_of(name); index.has_value()) {
      return SlotName{.index = *index, .name = std::move(name)};
    }
  }
  return std::unexpected("slot is not MEM1, MEM2, MEM3 or MEM4");
}

/**
 * The file of a memory slot: the frame encoding of its frame with the slot's trace mode, trace number and the
 * server's group delay of the frame in the measure header.
 *
 * @param slot the slot
 * @param device the device id the header carries
 *
 * @return the file bytes, or nullopt when the slot is empty
 */
std::optional<std::string> memory_file(measure::Memory::Slot const &slot, std::string const &device) {
  if(slot.frame == nullptr) {
    return std::nullopt;
  }
  nlohmann::json measure{{"trace_mode", mode_name(slot.mode)}, {"trace", slot.trace}};
  if(!slot.delay.empty()) {
    // The server's group delay of the stored frame travels with it, so the memory's delay view keeps the server's
    // values instead of the browser's ±2-point fallback.
    nlohmann::json delay = nlohmann::json::object();
    for(auto const &[id, values] : slot.delay) {
      delay[id] = limited_array(values);
    }
    measure["delay"] = std::move(delay);
  }
  return device::encode_frame(*slot.frame, device, nlohmann::json{{"measure", std::move(measure)}});
}

/**
 * The group delay arrays a memory file's measure header carries, keyed by channel id: every number a double or one of
 * the "nan", "inf" and "-inf" texts.
 *
 * @param bytes the file
 *
 * @return the map, empty when the header carries no delay
 */
Parsed<std::map<device::Id, std::vector<double>>> file_delay(std::string const &bytes) {
  std::map<device::Id, std::vector<double>> delay;
  if(bytes.size() < 4) {
    return delay; // file_mode refuses a file this short already
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  auto const measure = header.is_object() ? header.find("measure") : header.end();
  if(measure == header.end() || !measure->is_object()) {
    return delay;
  }
  auto const field = measure->find("delay");
  if(field == measure->end()) {
    return delay;
  }
  if(!field->is_object()) {
    return std::unexpected("the file's delay is not an object of arrays");
  }
  for(auto const &[id, values] : field->items()) {
    if(!values.is_array()) {
      return std::unexpected("the file's delay is not an object of arrays");
    }
    std::vector<double> numbers;
    for(auto const &value : values) {
      if(value.is_number()) {
        numbers.push_back(value.get<double>());
      } else if(value.is_string()) {
        auto const text = value.get<std::string>();
        if(text == "nan") {
          numbers.push_back(NAN);
        } else if(text == "inf") {
          numbers.push_back(std::numeric_limits<double>::infinity());
        } else if(text == "-inf") {
          numbers.push_back(-std::numeric_limits<double>::infinity());
        } else {
          return std::unexpected("the file's delay is not an object of arrays");
        }
      } else {
        return std::unexpected("the file's delay is not an object of arrays");
      }
    }
    delay.emplace(id, std::move(numbers));
  }
  return delay;
}

/**
 * The trace mode and trace number a memory file's header carries; a file cannot carry `blank`, no store makes one.
 *
 * @param bytes the file
 *
 * @return the pair, clear_write and 1 when the header carries no measure object
 */
Parsed<std::pair<measure::TraceMode, std::uint32_t>> file_mode(std::string const &bytes) {
  if(bytes.size() < 4) {
    return std::unexpected("the file is not a frame message");
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  if(!header.is_object()) {
    return std::unexpected("the file is not a frame message");
  }
  auto const measure = header.find("measure");
  if(measure == header.end() || !measure->is_object()) {
    return std::pair{measure::TraceMode::clear_write, 1U};
  }
  auto const mode = measure->find("trace_mode");
  if(mode == measure->end() || !mode->is_string()) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  auto const found = lookup(trace_modes, mode->get<std::string>());
  if(!found.has_value() || found.value() == measure::TraceMode::blank) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  std::uint32_t trace = 1;
  if(auto const number = measure->find("trace"); number != measure->end()) {
    std::int64_t const value = number->is_number_integer() ? number->get<std::int64_t>() : 0;
    if(value < 1 || value > last_trace) {
      return std::unexpected("the file's trace is not within 1-6");
    }
    trace = static_cast<std::uint32_t>(value);
  }
  return std::pair{found.value(), trace};
}

/**
 * The reason a memory file does not fit the stream, or nullopt when it does. The channels match by id — a processed
 * frame delivers one channel per trace, so ids repeat and the count need not equal the stream's — and on unit and
 * complex-or-not against the device's last frame for that id when it has one.
 *
 * @param file the frame the file holds
 * @param stream the stream the request names
 * @param last the device's last frame on that stream, or nullptr when it has none
 *
 * @return the reason, or nullopt
 */
std::optional<std::string> check_memory_file(device::Frame const &file, device::Stream const &stream, device::Frame const *last) {
  if(file.stream != stream.id) {
    return "the file's stream is not " + stream.id;
  }
  if(file.y.has_value()) {
    return "the file's frame is 2-D";
  }
  for(auto const &channel : file.channels) {
    if(std::ranges::find(stream.channels, channel.id) == stream.channels.end()) {
      return "the file's channels do not match the stream's";
    }
    if(last == nullptr) {
      continue;
    }
    auto const raw = std::ranges::find(last->channels, channel.id, &device::Channel::id);
    if(raw == last->channels.end()) {
      continue;
    }
    bool const complex_file = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    bool const complex_raw = std::holds_alternative<std::vector<std::complex<float>>>(raw->data);
    bool const corrected = std::ranges::contains(file.provenance, device::Id{"transducers"}, &std::pair<device::Id, device::Value>::first);
    if((channel.unit != raw->unit && !corrected) || complex_file != complex_raw) {
      return "the file's channels do not match the stream's";
    }
  }
  return std::nullopt;
}

// The answer's file of a slot, or why when the slot is empty.
Parsed<nlohmann::json> slot_reply(measure::Memory const &memory, SlotName const &slot, std::string const &device) {
  auto const file = memory_file(memory.slots[slot.index], device);
  if(!file.has_value()) {
    return std::unexpected("memory " + slot.name + " holds no trace");
  }
  return file_reply(*file);
}

} // namespace

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_store() {
  auto const slot = read_slot(params);
  if(!slot.has_value()) {
    return std::unexpected(slot.error());
  }
  auto &memory = entry.memories[key];
  std::uint32_t trace_no = 1;
  if(auto const trace = params.find("trace"); trace != params.end()) {
    std::int64_t const value = trace->is_number_integer() ? trace->get<std::int64_t>() : 0;
    if(value < 1 || value > last_trace) {
      return std::unexpected("trace is not within 1-6");
    }
    trace_no = static_cast<std::uint32_t>(value);
  }
  // The slot records the stored-from trace's mode and number; without a processor the traces are the defaults: trace 1
  // clear_write, traces 2–6 blank.
  auto const held = entry.measures.find(key);
  auto const unheld = trace_no == 1 ? measure::TraceMode::clear_write : measure::TraceMode::blank;
  auto const mode = held != entry.measures.end() ? held->second.settings().traces[trace_no - 1].mode : unheld;
  if(mode == measure::TraceMode::blank) {
    return std::unexpected("trace " + std::to_string(trace_no) + " is blank");
  }
  if(memory.last.frame == nullptr) {
    return std::unexpected("no frame yet");
  }
  std::shared_ptr<device::Frame const> frame = memory.last.frame;
  // The trace's channel: where layer 2 put it, else the channel its source names on the unprocessed frame.
  std::optional<std::size_t> place;
  if(memory.last.places.has_value()) {
    place = memory.last.places.value()[trace_no - 1];
  } else {
    auto const source = held != entry.measures.end() ? held->second.settings().traces[trace_no - 1].source : device::Id{};
    auto const found = source.empty() ? frame->channels.begin() : std::ranges::find(frame->channels, source, &device::Channel::id);
    if(found != frame->channels.end()) {
      place = static_cast<std::size_t>(found - frame->channels.begin());
    }
  }
  if(!place.has_value()) {
    return std::unexpected("trace " + std::to_string(trace_no) + " delivers no channel");
  }
  if(!is_complex(frame->channels[place.value()])) {
    auto one = std::make_shared<device::Frame>(*frame);
    one->channels = {frame->channels[place.value()]};
    frame = std::move(one);
  }
  // A device frame layer 2 did not process records under clear_write.
  memory.slots[slot->index] = measure::Memory::Slot{.frame = std::move(frame),
                                                    .mode = memory.last.processed ? mode : measure::TraceMode::clear_write,
                                                    .trace = trace_no,
                                                    .delay = memory.last.delay};
  return slot_reply(memory, *slot, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_clear() {
  auto const slot = read_slot(params);
  if(!slot.has_value()) {
    return std::unexpected(slot.error());
  }
  entry.memories[key].slots[slot->index] = measure::Memory::Slot{};
  return nlohmann::json::object();
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_save() {
  auto const slot = read_slot(params);
  if(!slot.has_value()) {
    return std::unexpected(slot.error());
  }
  return slot_reply(entry.memories[key], *slot, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_load() {
  auto const slot = read_slot(params);
  if(!slot.has_value()) {
    return std::unexpected(slot.error());
  }
  auto &memory = entry.memories[key];
  auto const bytes = file_bytes(params);
  if(!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  auto const text = to_string(*bytes);
  auto decoded = device::decode_frame(text);
  if(!decoded.has_value()) {
    return std::unexpected(decoded.error().message);
  }
  auto const last = entry.last_frames.find(stream.id);
  device::Frame const *const last_frame = last == entry.last_frames.end() ? nullptr : last->second.get();
  if(auto const fit = check_memory_file(decoded->second, stream, last_frame); fit.has_value()) {
    return std::unexpected(*fit);
  }
  auto const mode = file_mode(text);
  if(!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  auto delay = file_delay(text);
  if(!delay.has_value()) {
    return std::unexpected(delay.error());
  }
  // An older file may hold several real channels; it records no channel place, so the first one is its trace's.
  if(decoded->second.channels.size() > 1 && std::ranges::none_of(decoded->second.channels, is_complex)) {
    decoded->second.channels.erase(decoded->second.channels.begin() + 1, decoded->second.channels.end());
  }
  memory.slots[slot->index] = measure::Memory::Slot{
      .frame = std::make_shared<device::Frame>(std::move(decoded->second)), .mode = mode->first, .trace = mode->second, .delay = std::move(*delay)};
  return slot_reply(memory, *slot, entry.id);
}

} // namespace rfbench::server
