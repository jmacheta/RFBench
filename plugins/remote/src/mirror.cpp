// What the remote server's messages say about the device: the decoding of its events and answers into the device model,
// without any I/O.

#include <algorithm>
#include <limits>
#include <utility>

#include "remote_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::plugins::remote {
namespace {

using nlohmann::json;

device::Error malformed(std::string what) {
  return device::Error{.code = device::Code::io_error, .message = "the server sent " + std::move(what), .id = ""};
}

// A member of an object, or a null value when it is missing.
json const &member(json const &object, std::string_view name) {
  static json const none;
  if (!object.is_object()) {
    return none;
  }
  auto const found = object.find(name);
  return found == object.end() ? none : *found;
}

std::string text_of(json const &object, std::string_view name) {
  json const &value = member(object, name);
  return value.is_string() ? value.get<std::string>() : std::string{};
}

double fraction_of(json const &object) {
  json const &value = member(object, "fraction");
  return value.is_number() ? value.get<double>() : std::numeric_limits<double>::quiet_NaN();
}

std::optional<std::uint64_t> sequence_of(json const &object) {
  json const &value = member(object, "settings_sequence");
  if (!value.is_number_unsigned()) {
    return std::nullopt;
  }
  return value.get<std::uint64_t>();
}

device::Level level_of(std::string_view name) {
  if (name == "info") {
    return device::Level::info;
  }
  if (name == "warning") {
    return device::Level::warning;
  }
  if (name == "error") {
    return device::Level::error;
  }
  return name == "trace" ? device::Level::trace : device::Level::debug;
}

// The steady-clock time of an ISO 8601 UTC time of the server; an absurd one is held within a day of now.
SteadyTime steady_from_utc(std::chrono::system_clock::time_point utc) {
  constexpr std::chrono::hours day{24};
  auto const now = std::chrono::system_clock::now();
  // clamped before the difference, which would overflow for a time centuries away
  return std::chrono::steady_clock::now() + (std::clamp(utc, now - day, now + day) - now);
}

// Only what the schema holds, so that a server cannot grow the mirror without end.
void keep_known(std::map<device::Id, device::Value> &values, device::Values decoded,
                std::vector<device::Parameter> const &parameters) {
  for (auto &[id, value] : decoded) {
    if (std::ranges::find(parameters, id, &device::Parameter::id) != parameters.end()) {
      values[id] = std::move(value);
    }
  }
}

std::optional<device::Outcome> outcome_of(std::string_view name) {
  if (name == "applied") {
    return device::Outcome::applied;
  }
  if (name == "coerced") {
    return device::Outcome::coerced;
  }
  return name == "rejected" ? std::optional{device::Outcome::rejected} : std::nullopt;
}

} // namespace

device::Result<device::Values> decode_values(json const &object, std::vector<device::Parameter> const &parameters) {
  if (!object.is_object()) {
    return std::unexpected(malformed("values that are no object"));
  }
  device::Values values;
  for (auto const &[id, value] : object.items()) {
    auto const parameter = std::ranges::find(parameters, id, &device::Parameter::id);
    auto decoded = parameter != parameters.end() ? device::value_from_json(value, parameter->type)
                                                 : device::value_from_json(value);
    if (!decoded.has_value()) {
      return std::unexpected(malformed("a value of " + id + " that does not decode: " + decoded.error().message));
    }
    values.emplace_back(id, std::move(*decoded));
  }
  return values;
}

device::Error decode_error(json const &object) {
  std::string const name = text_of(object, "code");
  device::Error error{.code = device::Code::device_error, .message = text_of(object, "message"), .id = text_of(object, "target")};
  for (auto const code : {device::Code::invalid_argument, device::Code::unsupported, device::Code::busy,
                          device::Code::timeout, device::Code::cancelled, device::Code::device_error,
                          device::Code::disconnected, device::Code::io_error}) {
    if (device::enum_name(code) == name) {
      error.code = code;
    }
  }
  if (name == "not_controller") {
    error.code = device::Code::busy;
  } else if (name == "no_such_device") {
    error.code = device::Code::disconnected;
  } else if (name == "bad_request") {
    error.code = device::Code::invalid_argument;
  }
  return error;
}

device::Result<device::WriteReport> decode_report(json const &result, std::vector<device::Parameter> const &parameters) {
  json const &entries = member(result, "results");
  auto const sequence = sequence_of(result);
  if (!entries.is_array() || !sequence.has_value()) {
    return std::unexpected(malformed("a write result without results or settings_sequence"));
  }
  device::WriteReport report;
  report.settings_sequence = *sequence;
  for (auto const &entry : entries) {
    std::string const id = text_of(entry, "id");
    auto const outcome = outcome_of(text_of(entry, "outcome"));
    auto values = decode_values(json{{id, member(entry, "value")}}, parameters);
    if (!values.has_value()) {
      return std::unexpected(values.error());
    }
    if (!outcome.has_value()) {
      return std::unexpected(malformed("an unknown write outcome"));
    }
    report.results.push_back(device::WriteResult{.id = id,
                                                 .outcome = outcome.value(),
                                                 .value = std::move(values->front().second),
                                                 .message = text_of(entry, "message")});
  }
  auto changed = decode_values(member(result, "changed"), parameters);
  if (!changed.has_value()) {
    return std::unexpected(changed.error());
  }
  report.changed = std::move(*changed);
  return report;
}

device::Result<Notice> Mirror::apply(json const &message) {
  std::string const event = text_of(message, "event");
  json const &params = member(message, "params");
  if (event.empty() || !params.is_object()) {
    return std::unexpected(malformed("a message that is no event"));
  }
  if (event == "operation.done") {
    return DoneNotice{.operation = text_of(params, "operation"), .params = params};
  }
  if (event == "operation.progress") {
    return OperationNotice{.operation = text_of(params, "operation"), .fraction = fraction_of(params), .note = text_of(params, "note")};
  }
  std::string const about = text_of(params, "device");
  if (!device.empty() && about != device) {
    return Notice{};
  }
  if (event == "device.log") {
    return LogNotice{.level = level_of(text_of(params, "level")), .message = text_of(params, "message")};
  }
  if (device.empty()) {
    return Notice{}; // before device.open answered, only its log lines concern this device
  }
  if (event == "device.schema") {
    auto decoded = device::schema_from_json(member(params, "schema"));
    if (!decoded.has_value()) {
      return std::unexpected(malformed("a schema that does not decode: " + decoded.error().message));
    }
    std::string text = device::to_json(*decoded).dump(-1, ' ', false, json::error_handler_t::replace);
    // The streams the other server computes (spectra of IQ) are not the device's: the server here computes its own.
    std::erase_if(decoded->streams, [](device::Stream const &stream) { return !stream.source.empty(); });
    ++schema_events;
    if (text != schema_text) {
      schema_text = std::move(text);
      schema = std::move(*decoded);
      ++schema_version;
    }
    values.clear(); // every value follows a schema
  } else if (event == "device.values") {
    auto decoded = decode_values(member(params, "values"), schema.parameters);
    auto const sequence = sequence_of(params);
    if (!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    keep_known(values, std::move(*decoded), schema.parameters);
    settings_sequence = sequence.value_or(settings_sequence);
    ++values_events;
  } else if (event == "device.busy") {
    json const &busy = member(params, "busy");
    if (!busy.is_boolean()) {
      return std::unexpected(malformed("a busy state without busy"));
    }
    if (!busy.get<bool>()) {
      return BusyNotice{.until = std::nullopt, .note = {}};
    }
    auto const until = device::parse_iso_utc(text_of(params, "until"));
    return BusyNotice{.until = until.has_value() ? steady_from_utc(*until) : SteadyTime::max(), .note = text_of(params, "note")};
  } else if (event == "device.progress") {
    return SweepNotice{.fraction = fraction_of(params), .note = text_of(params, "note")};
  } else if (event == "device.unresponsive") {
    unresponsive = !member(params, "since").is_null();
  } else if (event == "device.closed") {
    json const &reason = member(params, "reason");
    gone = device::Error{.code = device::Code::disconnected,
                         .message = reason.is_null() ? std::string{"the device was closed at the server"}
                                                     : "the server lost the device: " + text_of(reason, "message"),
                         .id = ""};
  }
  return Notice{}; // an event this plugin has no use for
}

} // namespace rfbench::plugins::remote
