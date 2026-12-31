#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <format>
#include <limits>

#include "measure_requests_internal.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/measure/deembed.hpp"
#include "rfbench/measure/formats.hpp"

namespace rfbench::server {
namespace {

constexpr std::array<std::string_view, 4> s_parameters{"s11", "s21", "s12", "s22"}; // as FixturePoint::s
constexpr char const *delay_refusal = "the file's delay is not an array of arrays";

struct Place {
  std::size_t trace = 0; // indices
  std::size_t memory = 0;

  [[nodiscard]] measure::Memory::Slot &in(measure::Memory &memories) const {
    RFBENCH_ASSERT(trace < memories.slots.size() && memory < measure::memory_limit);
    return memories.slots[trace][memory];
  }
};

// The first memory of trace 1 by default.
Parsed<Place> read_place(nlohmann::json const &params) {
  auto const index = [&params](char const *key, std::int64_t last) -> Parsed<std::size_t> {
    auto const found = params.find(key);
    if(found == params.end()) {
      return 0;
    }
    std::int64_t const value = found->is_number_integer() ? found->get<std::int64_t>() : 0;
    if(value < 1 || value > last) {
      return std::unexpected(std::format("{} is not within 1-{}", key, last));
    }
    return static_cast<std::size_t>(value - 1);
  };
  return index("trace", last_trace).and_then([&](std::size_t trace) {
    return index("memory", measure::memory_limit).transform([trace](std::size_t memory) { return Place{.trace = trace, .memory = memory}; });
  });
}

/** A frame message with the slot's trace mode, group delay and unwrapped phase in the measure header; nullopt for an empty slot. */
std::optional<std::string> memory_file(measure::Memory::Slot const &slot, std::string const &device) {
  if(slot.frame == nullptr) {
    return std::nullopt;
  }
  nlohmann::json measure{{"trace_mode", mode_name(slot.mode)}};
  if(!slot.delay.empty()) {
    measure["delay"] = channel_arrays(slot.delay);
  }
  if(auto phase = measure::unwrapped_phase(slot.frame->channels.front()); !phase.empty()) {
    measure["unwrap"] = channel_arrays({std::move(phase)});
  }
  return device::encode_frame(*slot.frame, device, nlohmann::json{{"measure", std::move(measure)}});
}

/** The header's "measure" object of a frame message, null without one. */
Parsed<nlohmann::json> measure_part(std::string const &bytes) {
  char const *const no_frame = "the file is not a frame message";
  if(bytes.size() < 4) {
    return std::unexpected(no_frame);
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = device::parsed_json(bytes.substr(4, length));
  if(!header.is_object()) {
    return std::unexpected(no_frame);
  }
  auto const measure = header.find("measure");
  return measure == header.end() || !measure->is_object() ? nlohmann::json{} : *measure;
}

/** One array per channel, a number a double or "nan", "inf" and "-inf"; empty when the header carries no delay. */
Parsed<std::vector<std::vector<double>>> file_delay(nlohmann::json const &measure) {
  std::vector<std::vector<double>> delay;
  auto const field = measure.find("delay");
  if(field == measure.end()) {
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

/** clear_write when the header carries no measure object. No store makes a `blank`. */
Parsed<measure::TraceMode> file_mode(nlohmann::json const &measure) {
  if(measure.is_null()) {
    return measure::TraceMode::clear_write;
  }
  auto const mode = measure.find("trace_mode");
  if(mode == measure.end() || !mode->is_string()) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  auto const found = lookup(trace_modes, mode->get<std::string>());
  if(!found.has_value() || found.value() == measure::TraceMode::blank) {
    return std::unexpected("the file's trace_mode is not a trace mode");
  }
  return found.value();
}

/**
 * nullopt when the file fits the stream. Channels match by id, unit and complex-or-not against `last`, the device's last
 * frame or nullptr. A processed frame has one channel per trace, so ids repeat.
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
  if(device::frame_points(file) == 0) {
    return "the file's frame has no points";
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

// Or why there is none.
Parsed<nlohmann::json> memory_reply(measure::Memory &memories, Place place, std::string const &device) {
  auto const file = memory_file(place.in(memories), device);
  if(!file.has_value()) {
    return std::unexpected(std::format("trace {} has no memory {}", place.trace + 1, place.memory + 1));
  }
  return file_reply(*file);
}

/** The parameter of the trace out of a file of one or two ports; the frame has the stream's id. */
Parsed<device::Frame> touchstone_frame(std::string const &text, device::Stream const &stream, device::Id const &source) {
  RFBENCH_ASSERT(!stream.channels.empty());
  device::Id const &wanted = source.empty() ? stream.channels.front() : source;
  auto const found = std::ranges::find(s_parameters, std::string_view{wanted}); // NOLINT(readability-qualified-auto): an iterator, a class with MSVC
  if(found == s_parameters.end()) {
    return std::unexpected("a Touchstone file has no " + wanted);
  }
  auto which = static_cast<std::size_t>(found - s_parameters.begin());
  auto points = measure::parse_touchstone(text, 2);
  if(!points.has_value()) {
    if(auto one = measure::parse_touchstone(text, 1); one.has_value()) {
      if(which == 1 || which == 2) {
        return std::unexpected("the file has one port and no " + wanted);
      }
      which = 0;
      points = std::move(one);
    }
  }
  if(!points.has_value()) {
    return std::unexpected(points.error());
  }
  std::vector<double> freqs;
  std::vector<std::complex<float>> values;
  for(auto const &point : *points) {
    freqs.push_back(point.f);
    values.emplace_back(point.s[which]);
  }
  device::Frame frame;
  frame.stream = stream.id;
  frame.x = device::Axis{.points = std::move(freqs), .unit = "Hz"};
  frame.channels.push_back(device::Channel{.id = wanted, .unit = "", .data = std::move(values)});
  frame.provenance.emplace_back(measure::touchstone_file, device::Value{true});
  return frame;
}

measure::Memory::Slot slot_of_channel(device::Frame frame, std::vector<std::vector<double>> delay, std::size_t channel, measure::TraceMode mode) {
  RFBENCH_ASSERT(channel < frame.channels.size());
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
  auto const place = read_place(params);
  if(!place.has_value()) {
    return std::unexpected(place.error());
  }
  std::string const name = "trace " + std::to_string(place->trace + 1);
  auto &memory = entry.memories[key];
  auto const spec = current().traces[place->trace];
  if(spec.mode == measure::TraceMode::blank) {
    return std::unexpected(name + " is blank");
  }
  if(memory.last.frame == nullptr) {
    return std::unexpected("no frame yet");
  }
  // The trace's channel: where layer 2 put it, else the channel its source names on the unprocessed frame.
  auto const &channels = memory.last.frame->channels;
  std::optional<std::size_t> channel;
  if(memory.last.places.has_value()) {
    channel = (*memory.last.places)[place->trace];
  } else if(auto const found = spec.source.empty() ? channels.begin() : std::ranges::find(channels, spec.source, &device::Channel::id);
            found != channels.end()) {
    channel = static_cast<std::size_t>(found - channels.begin());
  }
  if(!channel.has_value()) {
    return std::unexpected(name + " delivers no channel");
  }
  auto const mode = memory.last.places.has_value() ? spec.mode : measure::TraceMode::clear_write;
  place->in(memory) = slot_of_channel(*memory.last.frame, memory.last.delay, *channel, mode);
  return memory_reply(memory, *place, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_clear() {
  auto const place = read_place(params);
  if(!place.has_value()) {
    return std::unexpected(place.error());
  }
  place->in(entry.memories[key]) = measure::Memory::Slot{};
  return nlohmann::json::object();
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_save() {
  auto const place = read_place(params);
  if(!place.has_value()) {
    return std::unexpected(place.error());
  }
  return memory_reply(entry.memories[key], *place, entry.id);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::memory_load() {
  auto const place = read_place(params);
  if(!place.has_value()) {
    return std::unexpected(place.error());
  }
  auto const bytes = file_bytes(params);
  if(!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  auto const text = to_string(*bytes);
  // a frame message begins with the length of its header, its fourth byte is 0
  if(text.size() > 3 && text[3] != '\0' && !stream.channels.empty() &&
     std::ranges::contains(s_parameters, std::string_view{stream.channels.front()})) {
    auto frame = touchstone_frame(text, stream, current().traces[place->trace].source);
    if(!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    auto delay = measure::group_delay(frame->channels.front(), std::get<std::vector<double>>(frame->x.points), current().delay_aperture);
    auto &memory = entry.memories[key];
    place->in(memory) = slot_of_channel(std::move(*frame), {std::move(delay)}, 0, measure::TraceMode::clear_write);
    return memory_reply(memory, *place, entry.id);
  }
  auto decoded = device::decode_frame(text);
  if(!decoded.has_value()) {
    return std::unexpected(decoded.error().message);
  }
  auto const last = entry.last_frames.find(stream.id);
  device::Frame const *const last_frame = last == entry.last_frames.end() ? nullptr : last->second.get();
  if(auto const fit = check_memory_file(decoded->second, stream, last_frame); fit.has_value()) {
    return std::unexpected(*fit);
  }
  auto const part = measure_part(text);
  if(!part.has_value()) {
    return std::unexpected(part.error());
  }
  auto const mode = file_mode(*part);
  if(!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  auto delay = file_delay(*part);
  if(!delay.has_value()) {
    return std::unexpected(delay.error());
  }
  // A recorded frame may hold several channels: the trace's own, else the first.
  auto const &channels = decoded->second.channels;
  auto const own = std::ranges::find(channels, current().traces[place->trace].source, &device::Channel::id);
  auto const channel = own == channels.end() ? std::size_t{0} : static_cast<std::size_t>(own - channels.begin());
  auto &memory = entry.memories[key];
  place->in(memory) = slot_of_channel(std::move(decoded->second), std::move(*delay), channel, *mode);
  return memory_reply(memory, *place, entry.id);
}

} // namespace rfbench::server
