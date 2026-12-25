// The memories of the traces: measure.store, clear, save and load, and their file, one frame message.

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

constexpr char const *delay_refusal = "the file's delay is not an array of arrays";

// The trace a memory method names, 1 by default.
Parsed<std::size_t> read_trace(nlohmann::json const &params) {
  auto const trace = params.find("trace");
  if(trace == params.end()) {
    return 0;
  }
  std::int64_t const value = trace->is_number_integer() ? trace->get<std::int64_t>() : 0;
  if(value < 1 || value > last_trace) {
    return std::unexpected("trace is not within 1-12");
  }
  return static_cast<std::size_t>(value - 1);
}

/**
 * The file of a memory slot: the frame encoding of its frame with the slot's trace mode and the server's group delay of
 * the frame in the measure header.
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
  nlohmann::json measure{{"trace_mode", mode_name(slot.mode)}};
  if(!slot.delay.empty()) {
    // The browser's own delay of a memory knows only the default aperture.
    measure["delay"] = channel_arrays(slot.delay);
  }
  return device::encode_frame(*slot.frame, device, nlohmann::json{{"measure", std::move(measure)}});
}

/**
 * The group delay arrays a memory file's measure header carries, one per channel: every number a double or one of the
 * "nan", "inf" and "-inf" texts.
 *
 * @param bytes the file
 *
 * @return the arrays, empty when the header carries no delay
 */
Parsed<std::vector<std::vector<double>>> file_delay(std::string const &bytes) {
  std::vector<std::vector<double>> delay;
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
  if(!field->is_array()) {
    return std::unexpected(delay_refusal);
  }
  for(auto const &values : *field) {
    if(values.is_null()) {
      delay.emplace_back();
      continue;
    }
    if(!values.is_array()) {
      return std::unexpected(delay_refusal);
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
          return std::unexpected(delay_refusal);
        }
      } else {
        return std::unexpected(delay_refusal);
      }
    }
    delay.push_back(std::move(numbers));
  }
  return delay;
}

/**
 * The trace mode a memory file's header carries; a file cannot carry `blank`, no store makes one.
 *
 * @param bytes the file
 *
 * @return the mode, clear_write when the header carries no measure object
 */
Parsed<measure::TraceMode> file_mode(std::string const &bytes) {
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
    return measure::TraceMode::clear_write;
  }
  auto const mode = measure->find("trace_mode");
  if(mode == measure->end() || !mode->is_string()) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  auto const found = lookup(trace_modes, mode->get<std::string>());
  if(!found.has_value() || found.value() == measure::TraceMode::blank) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  return found.value();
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
  if(file.channels.empty()) {
    return "the file's frame has no channel";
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

// The answer's file of a trace's memory, or why when it has none.
Parsed<nlohmann::json> memory_reply(measure::Memory const &memory, std::size_t trace, std::string const &device) {
  auto const file = memory_file(memory.slots[trace], device);
  if(!file.has_value()) {
    return std::unexpected("trace " + std::to_string(trace + 1) + " has no memory");
  }
  return file_reply(*file);
}

// Keeps one channel of a frame and its delay in a slot.
measure::Memory::Slot slot_of_channel(device::Frame frame, std::vector<std::vector<double>> delay, std::size_t channel, measure::TraceMode mode) {
  frame.channels = std::vector<device::Channel>{std::move(frame.channels[channel])};
  measure::Memory::Slot slot;
  slot.frame = std::make_shared<device::Frame const>(std::move(frame));
  slot.mode = mode;
  if(channel < delay.size() && !delay[channel].empty()) {
    slot.delay.push_back(std::move(delay[channel]));
  }
  return slot;
}

} // namespace

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_store() {
  auto const trace = read_trace(params);
  if(!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  std::string const name = "trace " + std::to_string(*trace + 1);
  auto &memory = entry.memories[key];
  auto const spec = current().traces[*trace];
  if(spec.mode == measure::TraceMode::blank) {
    return std::unexpected(name + " is blank");
  }
  if(memory.last.frame == nullptr) {
    return std::unexpected("no frame yet");
  }
  // The trace's channel: where layer 2 put it, else the channel its source names on the unprocessed frame.
  auto const &channels = memory.last.frame->channels;
  std::optional<std::size_t> place;
  if(memory.last.places.has_value()) {
    place = (*memory.last.places)[*trace];
  } else if(auto const found = spec.source.empty() ? channels.begin() : std::ranges::find(channels, spec.source, &device::Channel::id);
            found != channels.end()) {
    place = static_cast<std::size_t>(found - channels.begin());
  }
  if(!place.has_value()) {
    return std::unexpected(name + " delivers no channel");
  }
  auto const mode = memory.last.places.has_value() ? spec.mode : measure::TraceMode::clear_write;
  memory.slots[*trace] = slot_of_channel(*memory.last.frame, memory.last.delay, *place, mode);
  return memory_reply(memory, *trace, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_clear() {
  auto const trace = read_trace(params);
  if(!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  entry.memories[key].slots[*trace] = measure::Memory::Slot{};
  return nlohmann::json::object();
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_save() {
  auto const trace = read_trace(params);
  if(!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  return memory_reply(entry.memories[key], *trace, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_load() {
  auto const trace = read_trace(params);
  if(!trace.has_value()) {
    return std::unexpected(trace.error());
  }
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
  // A recorded frame may hold several channels: the trace's own, else the first.
  auto const &channels = decoded->second.channels;
  auto const own = std::ranges::find(channels, current().traces[*trace].source, &device::Channel::id);
  auto const place = own == channels.end() ? std::size_t{0} : static_cast<std::size_t>(own - channels.begin());
  auto &memory = entry.memories[key];
  memory.slots[*trace] = slot_of_channel(std::move(decoded->second), std::move(*delay), place, *mode);
  return memory_reply(memory, *trace, entry.id);
}

} // namespace rfbench::server
