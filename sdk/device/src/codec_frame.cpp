// The frame codec: one Frame as a binary message — a uint32 length, the compact JSON header and the channels' float32
// data — with its axes, its ISO 8601 UTC times, and the error object the protocol answers with.
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

// The message framing: a uint32 header length, then the header text, then the channels' data.
constexpr std::uint32_t length_field_bytes = 4;
constexpr std::uint32_t byte_bits = 8;
constexpr std::uint32_t float32_bytes = 4;
// The most a header's pad can add: a length is padded up to a multiple of 4.
constexpr std::uint32_t max_pad_bytes = 3;

// Hinnant's civil-date algorithm: the Gregorian cycle of 400 years holds 146097 days, a century 36524, four years 1460,
// a year 365; the algorithm's day zero (0000-03-01) is 719468 days before the Unix epoch.
constexpr std::int64_t era_years = 400;
constexpr std::int64_t era_days = 146097;
constexpr std::int64_t era_last_day = era_days - 1;
constexpr std::int64_t century_days = 36524;
constexpr std::int64_t four_year_days = 1460;
constexpr std::int64_t year_days = 365;
constexpr std::int64_t epoch_shift = 719468;
constexpr std::int64_t months_per_year = 12;
// The algorithm counts the months from March and groups them in fives of 30/31 days: 153 days in five months.
constexpr std::int64_t march_month_days = 153;
constexpr std::int64_t months_in_group = 5;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the one caller passes the named locals year, month and day in calendar order
std::int64_t days_from_civil(std::int64_t year, std::int64_t month, std::int64_t day) {
  // The year runs from March: January and February belong to the year that started the previous March.
  auto const shifted_year = month >= 3 ? year : year - 1;
  auto const era = (shifted_year >= 0 ? shifted_year : shifted_year - (era_years - 1)) / era_years;
  auto const year_of_era = shifted_year - (era * era_years);
  // The month counted from March, 0..11, then the days before it in that March-based year.
  auto const month_of_march = (month >= 3 ? month : month + months_per_year) - 3;
  auto const days_before_month = ((march_month_days * month_of_march) + 2) / months_in_group;
  auto const day_of_year = days_before_month + day - 1;
  auto const day_of_era = (year_of_era * year_days) + (year_of_era / 4) - (year_of_era / 100) + day_of_year;
  return (era * era_days) + day_of_era - epoch_shift;
}

} // namespace

Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text) {
  auto const fail = [&text](std::string_view why) {
    return std::unexpected(invalid("a frame time is ISO 8601 UTC with microseconds (" + std::string(why) + "): " + std::string(text)));
  };
  if(text.size() < 20 || text.back() != 'Z') {
    return fail("it must end in Z");
  }
  auto const read_int = [&text, &fail](std::size_t pos, std::size_t width) -> Result<std::int64_t> {
    if(pos + width > text.size()) {
      return fail("it is too short");
    }
    std::int64_t value = 0;
    auto const [last, error] =
        std::from_chars(text.data() + static_cast<std::ptrdiff_t>(pos), text.data() + static_cast<std::ptrdiff_t>(pos + width), value);
    if(error != std::errc{} || last != text.data() + static_cast<std::ptrdiff_t>(pos + width)) {
      return fail("it holds a number where digits belong");
    }
    return value;
  };
  // The fixed layout of "YYYY-MM-DDTHH:MM:SS.ffffffZ": the start and the width of every field, and the separators.
  constexpr std::size_t year_start = 0;
  constexpr std::size_t year_width = 4;
  constexpr std::size_t two_digits = 2;
  constexpr std::size_t month_start = 5;
  constexpr std::size_t day_start = 8;
  constexpr std::size_t hour_start = 11;
  constexpr std::size_t minute_start = 14;
  constexpr std::size_t second_start = 17;
  constexpr std::size_t fraction_start = 19; // the '.' of the fraction, or the 'Z' when there is none
  constexpr std::size_t dash_after_year = 4;
  constexpr std::size_t dash_after_month = 7;
  constexpr std::size_t time_separator = 10;
  constexpr std::size_t colon_after_hour = 13;
  constexpr std::size_t colon_after_minute = 16;
  constexpr std::int64_t last_month = 12;
  constexpr std::int64_t last_day = 31;
  constexpr std::int64_t last_hour = 23;
  constexpr std::int64_t last_minute = 59;
  constexpr std::int64_t last_second = 59;
  constexpr std::size_t max_fraction_digits = 6;
  constexpr std::int64_t seconds_per_day = 86400;
  constexpr std::int64_t seconds_per_hour = 3600;
  constexpr std::int64_t seconds_per_minute = 60;
  constexpr std::int64_t nanos_per_second = 1000000000LL;
  constexpr std::int64_t nanos_per_micro = 1000LL;

  auto const year = read_int(year_start, year_width);
  auto const month = read_int(month_start, two_digits);
  auto const day = read_int(day_start, two_digits);
  auto const hour = read_int(hour_start, two_digits);
  auto const minute = read_int(minute_start, two_digits);
  auto const second = read_int(second_start, two_digits);
  if(!year.has_value() || !month.has_value() || !day.has_value() || !hour.has_value() || !minute.has_value() || !second.has_value()) {
    return fail("its date or time is not a number");
  }
  if(*month < 1 || *month > last_month || *day < 1 || *day > last_day || *hour > last_hour || *minute > last_minute || *second > last_second) {
    return fail("its date or time is out of range");
  }
  if(text[dash_after_year] != '-' || text[dash_after_month] != '-' || text[time_separator] != 'T' || text[colon_after_hour] != ':' ||
     text[colon_after_minute] != ':') {
    return fail("it is not YYYY-MM-DDTHH:MM:SS");
  }
  std::int64_t micros = 0;
  std::size_t pos = fraction_start;
  if(text[pos] == '.') {
    ++pos;
    std::int64_t value = 0;
    std::size_t digits = 0;
    while(pos < text.size() - 1 && digits < max_fraction_digits && text[pos] >= '0' && text[pos] <= '9') {
      value = (value * 10) + (text[pos] - '0');
      ++pos;
      ++digits;
    }
    if(digits == 0) {
      return fail("the fraction holds no digits");
    }
    if(pos != text.size() - 1) {
      return fail("the fraction is not followed by Z");
    }
    static constexpr std::array<std::int64_t, max_fraction_digits> powers_of_ten{1, 10, 100, 1000, 10000, 100000};
    micros = value * powers_of_ten[max_fraction_digits - digits];
  } else if(pos != text.size() - 1) {
    return fail("the seconds are not followed by Z");
  }
  auto const seconds =
      (days_from_civil(*year, *month, *day) * seconds_per_day) + (*hour * seconds_per_hour) + (*minute * seconds_per_minute) + *second;
  // The system clock holds nanoseconds: refuse a time whose seconds and fraction cannot convert without overflow.
  constexpr std::int64_t nanos_max = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t seconds_limit = nanos_max / nanos_per_second;
  if(seconds > seconds_limit || seconds < -seconds_limit ||
     (seconds == seconds_limit && micros * nanos_per_micro > nanos_max - (seconds_limit * nanos_per_second))) {
    return fail("its year is outside the range the system clock can hold");
  }
  return std::chrono::system_clock::time_point{std::chrono::seconds(seconds) + std::chrono::microseconds(micros)};
}

namespace {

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
  auto const unit = field_string(json, "unit");
  if(!unit.has_value()) {
    return std::unexpected(unit.error());
  }
  axis.unit = *unit;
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

float read_float32_le(std::string_view bytes, std::size_t offset) {
  std::uint32_t bits = 0;
  for(auto const byte : iota(0U, float32_bytes)) {
    bits |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + byte])) << (byte * byte_bits);
  }
  return std::bit_cast<float>(bits);
}

// The channels of a header: one object each, real or complex, appended to the frame in order.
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
    auto const id = field_string(channel, "id");
    if(!id.has_value()) {
      return std::unexpected(id.error());
    }
    auto const unit = field_string(channel, "unit");
    if(!unit.has_value()) {
      return std::unexpected(unit.error());
    }
    auto const is_complex = field_bool(channel, "complex");
    if(!is_complex.has_value()) {
      return std::unexpected(is_complex.error());
    }
    if(*is_complex) {
      frame.channels.push_back(Channel{.id = *id, .unit = *unit, .data = std::vector<std::complex<float>>{}});
    } else {
      frame.channels.push_back(Channel{.id = *id, .unit = *unit, .data = std::vector<float>{}});
    }
  }
  return {};
}

// The header fields that are not the channels: the identity, the axes, the values and the flags of the frame.
Result<void> frame_fields_from_header(nlohmann::json const &header, Frame &frame) {
  auto const stream = field_string(header, "stream");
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
  frame.complete = header.contains("complete") ? *complete : true; // missing: the C++ default, a frame that is whole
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
  frame.stream = *stream;
  frame.sequence = *sequence;
  frame.settings_sequence = *settings_sequence;
  frame.time_start = *time_start;
  frame.time = *time;
  return {};
}

// The channels' data after the header: every channel holds x.count values (× y.count with a y), four or eight bytes each.
Result<void> channel_data_from_message(std::string_view bytes, Frame &frame, std::size_t data_start) {
  auto const x_count = axis_count(frame.x);
  auto const y_count = frame.y.has_value() ? axis_count(*frame.y) : 1;
  if(bytes.size() < data_start) {
    return std::unexpected(invalid("a frame message is truncated before its data"));
  }
  // The data size is checked against the message while it accumulates, so no product of the axis counts can wrap.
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
    auto const count = x_count * y_count;
    if(std::holds_alternative<std::vector<std::complex<float>>>(channel.data)) {
      auto &data = std::get<std::vector<std::complex<float>>>(channel.data);
      data.reserve(count);
      for(std::uint64_t n = 0; n < count; ++n) {
        data.emplace_back(read_float32_le(bytes, offset), read_float32_le(bytes, offset + 4));
        offset += 8;
      }
    } else {
      auto &data = std::get<std::vector<float>>(channel.data);
      data.reserve(count);
      for(std::uint64_t n = 0; n < count; ++n) {
        data.push_back(read_float32_le(bytes, offset));
        offset += 4;
      }
    }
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

// Frame times: ISO 8601 UTC with microseconds, "2026-12-10T10:42:54.123456Z"; the civil-date arithmetic is Hinnant's.
std::string format_iso_utc(std::chrono::system_clock::time_point const &time) {
  auto const total_micros = std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
  auto const floor_div = [](std::int64_t value, std::int64_t divisor) {
    auto const quotient = value / divisor;
    return value % divisor != 0 && (value < 0) != (divisor < 0) ? quotient - 1 : quotient;
  };
  constexpr std::int64_t micros_per_day = 86400000000LL;
  constexpr std::int64_t micros_per_hour = 3600000000LL;
  constexpr std::int64_t micros_per_minute = 60000000LL;
  constexpr std::int64_t micros_per_second = 1000000LL;
  constexpr std::int64_t seconds_per_minute = 60;
  auto const days = floor_div(total_micros, micros_per_day);
  auto const rest = total_micros - (days * micros_per_day); // [0, 86400 s) in microseconds
  std::int64_t year = 0;
  std::int64_t month = 0;
  std::int64_t day = 0;
  {
    // The inverse of days_from_civil: the day number back to its civil date.
    auto const shifted = days + epoch_shift;
    auto const era = floor_div(shifted, era_days);
    auto const day_of_era = shifted - (era * era_days);
    auto const year_of_era = ((day_of_era - (day_of_era / four_year_days)) + (day_of_era / century_days) - (day_of_era / era_last_day)) / year_days;
    year = year_of_era + (era * era_years);
    auto const day_of_year = day_of_era - ((year_days * year_of_era) + (year_of_era / 4) - (year_of_era / 100));
    auto const march_month = ((months_in_group * day_of_year) + 2) / march_month_days;
    day = day_of_year - (((march_month_days * march_month) + 2) / months_in_group) + 1;
    month = (march_month < 10 ? march_month : march_month - months_per_year) + 3;
    if(month <= 2) {
      year += 1;
    }
  }
  // Wide enough for any int64 field, so snprintf cannot truncate.
  constexpr std::size_t time_text_capacity = 96;
  std::array<char, time_text_capacity> text{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): C++26 has no calendar formatter for a time_point; the buffer holds every length
  (void)std::snprintf(text.data(), text.size(), "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%06lldZ", static_cast<long long>(year),
                      static_cast<long long>(month), static_cast<long long>(day), static_cast<long long>(rest / micros_per_hour),
                      static_cast<long long>((rest / micros_per_minute) % seconds_per_minute),
                      static_cast<long long>((rest / micros_per_second) % seconds_per_minute), static_cast<long long>(rest % micros_per_second));
  return std::string{text.data()};
}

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
  header["gap"] = frame.gap;
  header["uncalibrated"] = frame.uncalibrated;
  header["overload"] = frame.overload;
  if(extra.is_object()) {
    header.update(extra);
  }
  auto const text = header.dump();

  // The wire's data is little-endian float32, the memory layout of every supported host, so a channel is copied whole.
  static_assert(std::endian::native == std::endian::little);
  auto const bytes_of = [](Channel const &channel) {
    return std::visit([](auto const &data) { return std::as_bytes(std::span{data}); }, channel.data);
  };
  std::string message;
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
  auto const device = field_string(header, "device");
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
  return std::pair<std::string, Frame>{*device, std::move(frame)};
}

} // namespace rfbench::device
