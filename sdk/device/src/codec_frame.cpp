// A uint32 length, the compact JSON header, then the channels' float32 data.
#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json_internal.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::device {
namespace {

constexpr std::uint32_t length_field_bytes = 4;
constexpr std::uint32_t byte_bits = 8;
// The channels' data is copied whole: the wire is little-endian float32.
static_assert(std::endian::native == std::endian::little && sizeof(float) == 4);
// A length is padded up to a multiple of 4.
constexpr std::uint32_t max_pad_bytes = 3;

nlohmann::json axis_to_json(Axis const &axis) {
  nlohmann::json out;
  std::visit(
      [&out](auto const &form) {
        using Form = std::decay_t<decltype(form)>;
        if constexpr(std::is_same_v<Form, Grid>) {
          out["start"] = form.start;
          out["stop"] = form.stop;
          out["count"] = form.count;
        } else {
          out["points"] = form;
        }
      },
      axis.points);
  out["unit"] = axis.unit;
  return out;
}

Result<Axis> axis_from_json(nlohmann::json const &json) {
  if(!json.is_object()) {
    return std::unexpected(
        invalid("a frame axis is a JSON object with start/stop/count/unit or points/unit, found " + std::string(json.type_name())));
  }
  Axis axis;
  if(json.contains("start") && json.contains("stop")) { // both or neither: at("stop") alone would throw
    auto const start = double_from_json(json.at("start"), "an axis's start");
    if(!start.has_value()) {
      return std::unexpected(start.error());
    }
    auto const stop = double_from_json(json.at("stop"), "an axis's stop");
    if(!stop.has_value()) {
      return std::unexpected(stop.error());
    }
    auto const count = field_uint(json, "count");
    if(!count.has_value()) {
      return std::unexpected(count.error());
    }
    if(*count > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(invalid("an axis count does not fit in 32 bits"));
    }
    axis.points = Grid{.start = *start, .stop = *stop, .count = static_cast<std::uint32_t>(*count)};
  } else if(json.contains("points")) {
    if(!json.at("points").is_array()) {
      return std::unexpected(invalid("an axis's points are a JSON array, found " + std::string(json.at("points").type_name())));
    }
    std::vector<double> points;
    points.reserve(json.at("points").size());
    for(auto const &point : json.at("points")) {
      auto const value = double_from_json(point, "an axis point");
      if(!value.has_value()) {
        return std::unexpected(value.error());
      }
      points.push_back(*value);
    }
    axis.points = std::move(points);
  } else {
    return std::unexpected(invalid("a frame axis holds start/stop/count or points"));
  }
  auto unit = field_string(json, "unit");
  if(!unit.has_value()) {
    return std::unexpected(unit.error());
  }
  axis.unit = std::move(*unit);
  return axis;
}

std::uint64_t axis_count(Axis const &axis) {
  return std::visit(
      []<class T>(T const &form) -> std::uint64_t {
        if constexpr(std::is_same_v<T, Grid>) {
          return form.count;
        } else {
          return form.size();
        }
      },
      axis.points);
}

Result<void> channels_from_header(nlohmann::json const &header, Frame &frame) {
  auto const channels_member = required_field(header, "channels");
  if(!channels_member.has_value()) {
    return std::unexpected(channels_member.error());
  }
  if(!(*channels_member)->is_array()) {
    return std::unexpected(invalid("a frame's channels are a JSON array, found " + std::string((*channels_member)->type_name())));
  }
  for(auto const &channel : **channels_member) {
    if(!channel.is_object()) {
      return std::unexpected(invalid("a frame channel is a JSON object with id, unit and complex, found " + std::string(channel.type_name())));
    }
    auto id = field_string(channel, "id");
    if(!id.has_value()) {
      return std::unexpected(id.error());
    }
    auto unit = field_string(channel, "unit");
    if(!unit.has_value()) {
      return std::unexpected(unit.error());
    }
    auto const is_complex = field_bool(channel, "complex");
    if(!is_complex.has_value()) {
      return std::unexpected(is_complex.error());
    }
    Channel &added = frame.channels.emplace_back(Channel{.id = std::move(*id), .unit = std::move(*unit), .data = std::vector<float>{}});
    if(*is_complex) {
      added.data = std::vector<std::complex<float>>{};
    }
  }
  return {};
}

Result<void> frame_fields_from_header(nlohmann::json const &header, Frame &frame) {
  auto stream = field_string(header, "stream");
  if(!stream.has_value()) {
    return std::unexpected(stream.error());
  }
  auto const sequence = field_uint(header, "sequence");
  if(!sequence.has_value()) {
    return std::unexpected(sequence.error());
  }
  auto const settings_sequence = field_uint(header, "settings_sequence");
  if(!settings_sequence.has_value()) {
    return std::unexpected(settings_sequence.error());
  }
  auto const time_start_text = field_string(header, "time_start");
  if(!time_start_text.has_value()) {
    return std::unexpected(time_start_text.error());
  }
  auto const time_text = field_string(header, "time");
  if(!time_text.has_value()) {
    return std::unexpected(time_text.error());
  }
  auto const time_start = parse_iso_utc(*time_start_text);
  if(!time_start.has_value()) {
    return std::unexpected(time_start.error());
  }
  auto const time = parse_iso_utc(*time_text);
  if(!time.has_value()) {
    return std::unexpected(time.error());
  }
  auto const x_member = required_field(header, "x");
  if(!x_member.has_value()) {
    return std::unexpected(x_member.error());
  }
  auto x_axis = axis_from_json(**x_member);
  if(!x_axis.has_value()) {
    return std::unexpected(x_axis.error());
  }
  frame.x = std::move(*x_axis);
  auto const y_member = required_field(header, "y");
  if(!y_member.has_value()) {
    return std::unexpected(y_member.error());
  }
  if(!(*y_member)->is_null()) {
    auto y_axis = axis_from_json(**y_member);
    if(!y_axis.has_value()) {
      return std::unexpected(y_axis.error());
    }
    frame.y = std::move(*y_axis);
  }
  if(auto const channels = channels_from_header(header, frame); !channels.has_value()) {
    return std::unexpected(channels.error());
  }
  auto const provenance_member = required_field(header, "provenance");
  if(!provenance_member.has_value()) {
    return std::unexpected(provenance_member.error());
  }
  auto provenance = values_from_json(**provenance_member);
  if(!provenance.has_value()) {
    return std::unexpected(provenance.error());
  }
  frame.provenance = std::move(*provenance);
  auto const info_member = required_field(header, "info");
  if(!info_member.has_value()) {
    return std::unexpected(info_member.error());
  }
  auto info = values_from_json(**info_member);
  if(!info.has_value()) {
    return std::unexpected(info.error());
  }
  frame.info = std::move(*info);
  auto const complete = field_bool(header, "complete");
  if(!complete.has_value()) {
    return std::unexpected(complete.error());
  }
  auto const gap = field_bool(header, "gap");
  if(!gap.has_value()) {
    return std::unexpected(gap.error());
  }
  auto const uncalibrated = field_bool(header, "uncalibrated");
  if(!uncalibrated.has_value()) {
    return std::unexpected(uncalibrated.error());
  }
  auto const overload = field_bool(header, "overload");
  if(!overload.has_value()) {
    return std::unexpected(overload.error());
  }
  frame.complete = header.contains("complete") ? *complete : true;
  if(header.contains("swept")) {
    auto const swept = field_uint(header, "swept");
    if(!swept.has_value()) {
      return std::unexpected(swept.error());
    }
    frame.swept = static_cast<std::uint32_t>(std::min<std::uint64_t>(*swept, axis_count(frame.x)));
  }
  frame.gap = *gap;
  frame.uncalibrated = *uncalibrated;
  frame.overload = *overload;
  auto const sweep_member = required_field(header, "device_sweep_count");
  if(!sweep_member.has_value()) {
    return std::unexpected(sweep_member.error());
  }
  if(!(*sweep_member)->is_null()) {
    auto const count = field_uint(header, "device_sweep_count");
    if(!count.has_value()) {
      return std::unexpected(count.error());
    }
    frame.device_sweep_count = *count;
  }
  frame.stream = std::move(*stream);
  frame.sequence = *sequence;
  frame.settings_sequence = *settings_sequence;
  frame.time_start = *time_start;
  frame.time = *time;
  return {};
}

Result<void> channel_data_from_message(std::string_view bytes, Frame &frame, std::size_t data_start) {
  auto const x_count = axis_count(frame.x);
  auto const y_count = frame.y.has_value() ? axis_count(*frame.y) : 1;
  if(bytes.size() < data_start) {
    return std::unexpected(invalid("a frame message is truncated before its data"));
  }
  // Checked while it accumulates, so no product of the axis counts can wrap.
  auto const available = bytes.size() - data_start;
  constexpr std::uint64_t uint64_max = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t expected = 0;
  for(auto const &channel : frame.channels) {
    auto const is_complex = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    if(x_count != 0 && y_count > uint64_max / x_count) {
      return std::unexpected(invalid("a frame's axis counts do not fit in 64 bits"));
    }
    auto const values = x_count * y_count;
    std::uint64_t const stride = is_complex ? 8 : 4;
    if(values > available / stride) {
      return std::unexpected(invalid("a frame holds fewer data bytes than its channels name"));
    }
    expected += values * stride;
    if(expected > available) {
      return std::unexpected(invalid("a frame holds more data bytes than the message carries"));
    }
  }
  if(expected != available) {
    return std::unexpected(invalid("a frame holds " + std::to_string(expected) + " data bytes, found " + std::to_string(available)));
  }
  std::size_t offset = data_start;
  for(auto &channel : frame.channels) {
    std::visit(
        [&](auto &data) {
          data.resize(x_count * y_count);
          auto const into = std::as_writable_bytes(std::span{data});
          std::ranges::copy(std::as_bytes(std::span{bytes.substr(offset, into.size())}), into.begin());
          offset += into.size();
        },
        channel.data);
  }
  return {};
}

} // namespace

std::string_view enum_name(Code code) {
  switch(code) {
  case Code::invalid_argument:
    return "invalid_argument";
  case Code::unsupported:
    return "unsupported";
  case Code::busy:
    return "busy";
  case Code::timeout:
    return "timeout";
  case Code::cancelled:
    return "cancelled";
  case Code::device_error:
    return "device_error";
  case Code::disconnected:
    return "disconnected";
  case Code::io_error:
    return "io_error";
  }
  return "invalid_argument"; // unreachable: every Code is listed
}

std::optional<Code> code_from_name(std::string_view name) {
  for(Code const code : {Code::invalid_argument, Code::unsupported, Code::busy, Code::timeout, Code::cancelled, Code::device_error,
                         Code::disconnected, Code::io_error}) {
    if(enum_name(code) == name) {
      return code;
    }
  }
  return std::nullopt;
}

std::string_view outcome_name(Outcome outcome) {
  switch(outcome) {
  case Outcome::applied:
    return "applied";
  case Outcome::coerced:
    return "coerced";
  case Outcome::rejected:
    return "rejected";
  }
  return "rejected"; // unreachable: every Outcome is listed
}

std::string json_text(nlohmann::json const &message) { return message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace); }

nlohmann::json to_json(Error const &error) {
  nlohmann::json out{{"code", std::string(enum_name(error.code))}, {"message", error.message}};
  if(!error.id.empty()) {
    out["target"] = error.id;
  }
  return out;
}

std::string encode_frame(Frame const &frame, std::string_view device, nlohmann::json const &extra) {
  nlohmann::json channels = nlohmann::json::array();
  for(auto const &channel : frame.channels) {
    channels.push_back(nlohmann::json{
        {"id", channel.id}, {"unit", channel.unit}, {"complex", std::holds_alternative<std::vector<std::complex<float>>>(channel.data)}});
  }
  nlohmann::json header;
  header["device"] = std::string(device);
  header["stream"] = frame.stream;
  header["sequence"] = frame.sequence;
  header["settings_sequence"] = frame.settings_sequence;
  header["time_start"] = format_iso_utc(frame.time_start);
  header["time"] = format_iso_utc(frame.time);
  header["device_sweep_count"] = frame.device_sweep_count.has_value() ? nlohmann::json(*frame.device_sweep_count) : nlohmann::json(nullptr);
  header["x"] = axis_to_json(frame.x);
  header["y"] = frame.y.has_value() ? nlohmann::json(axis_to_json(*frame.y)) : nlohmann::json(nullptr);
  header["channels"] = std::move(channels);
  header["provenance"] = to_json(frame.provenance);
  header["info"] = to_json(frame.info);
  header["complete"] = frame.complete;
  if(frame.swept.has_value()) {
    header["swept"] = *frame.swept;
  }
  header["gap"] = frame.gap;
  header["uncalibrated"] = frame.uncalibrated;
  header["overload"] = frame.overload;
  if(extra.is_object()) {
    header.update(extra);
  }
  auto const text = json_text(header);

  auto const bytes_of = [](Channel const &channel) {
    return std::visit([](auto const &data) { return std::as_bytes(std::span{data}); }, channel.data);
  };
  std::string message;
  RFBENCH_ASSERT(std::in_range<std::uint32_t>(text.size()));
  auto const length = static_cast<std::uint32_t>(text.size());
  std::size_t data_bytes = 0;
  for(auto const &channel : frame.channels) {
    data_bytes += bytes_of(channel).size();
  }
  message.reserve(length_field_bytes + text.size() + max_pad_bytes + data_bytes);
  for(auto const byte : iota(0U, length_field_bytes)) {
    message.push_back(static_cast<char>((length >> (byte * byte_bits)) & 0xFFU));
  }
  message.append(text);
  message.append((length_field_bytes - (length % length_field_bytes)) % length_field_bytes, '\0');
  for(auto const &channel : frame.channels) {
    auto const data = bytes_of(channel);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the object bytes are the wire bytes
    message.append(reinterpret_cast<char const *>(data.data()), data.size());
  }
  return message;
}

Result<std::pair<std::string, Frame>> decode_frame(std::string_view bytes) {
  if(bytes.size() < length_field_bytes) {
    return std::unexpected(invalid("a frame message starts with a 4-byte little-endian header length"));
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, length_field_bytes)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * byte_bits);
  }
  if(static_cast<std::uint64_t>(length_field_bytes) + length > bytes.size()) {
    return std::unexpected(invalid("a frame message holds fewer bytes than its header length names"));
  }
  auto const header = nlohmann::json::parse(bytes.substr(length_field_bytes, length), nullptr, false);
  if(header.is_discarded() || !header.is_object()) {
    return std::unexpected(invalid("a frame header is a JSON object"));
  }

  Frame frame;
  auto device = field_string(header, "device");
  if(!device.has_value()) {
    return std::unexpected(device.error());
  }
  if(auto const fields = frame_fields_from_header(header, frame); !fields.has_value()) {
    return std::unexpected(fields.error());
  }
  auto const pad = (length_field_bytes - (length % length_field_bytes)) % length_field_bytes;
  auto const data_start = static_cast<std::size_t>(length_field_bytes) + length + pad;
  if(auto const data = channel_data_from_message(bytes, frame, data_start); !data.has_value()) {
    return std::unexpected(data.error());
  }
  return std::pair<std::string, Frame>{std::move(*device), std::move(frame)};
}

} // namespace rfbench::device
