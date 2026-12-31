#include <algorithm>
#include <limits>
#include <utility>

#include "remote_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::plugins::remote {
namespace {

using nlohmann::json;

// A null value when it is missing.
json const &member(json const &object, std::string_view name) {
  static json const none;
  if(!object.is_object()) {
    return none;
  }
  auto const found = object.find(name);
  return found == object.end() ? none : *found;
}

double fraction_of(json const &object) {
  json const &value = member(object, "fraction");
  return value.is_number() ? value.get<double>() : std::numeric_limits<double>::quiet_NaN();
}

std::optional<std::uint64_t> sequence_of(json const &object) {
  json const &value = member(object, "settings_sequence");
  if(!value.is_number_unsigned()) {
    return std::nullopt;
  }
  return value.get<std::uint64_t>();
}

device::Level level_of(std::string_view name) {
  if(name == "info") {
    return device::Level::info;
  }
  if(name == "warning") {
    return device::Level::warning;
  }
  if(name == "error") {
    return device::Level::error;
  }
  return name == "trace" ? device::Level::trace : device::Level::debug;
}

SteadyTime end_in(json const &seconds) {
  if(!seconds.is_number()) {
    return SteadyTime::max(); // no end is known
  }
  constexpr double day_s = 86400; // bounded before the sum, which would overflow for centuries
  auto const span = std::chrono::duration<double>(std::clamp(seconds.get<double>(), 0.0, day_s));
  return std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(span);
}

} // namespace

device::Error malformed(std::string what) {
  return device::Error{.code = device::Code::io_error, .message = "the server sent " + std::move(what), .id = ""};
}

std::string text_of(json const &object, std::string_view name) {
  json const &value = member(object, name);
  return value.is_string() ? value.get<std::string>() : std::string{};
}

device::Result<device::Values> decode_values(json const &object, std::vector<device::Parameter> const &parameters) {
  auto values = device::values_from_json(object, parameters);
  if(!values.has_value()) {
    return std::unexpected(malformed(values.error().message));
  }
  // Only what the schema holds, so that a server cannot grow what is kept without end.
  std::erase_if(*values, [&](auto const &entry) { return std::ranges::find(parameters, entry.first, &device::Parameter::id) == parameters.end(); });
  return values;
}

device::Error decode_error(json const &object) {
  std::string const name = text_of(object, "code");
  device::Error error{.code = device::code_from_name(name).value_or(device::Code::device_error),
                      .message = text_of(object, "message"),
                      .id = text_of(object, "target")};
  if(name == "no_such_device") {
    error.code = device::Code::disconnected;
  } else if(name == "bad_request") {
    error.code = device::Code::invalid_argument;
  }
  return error;
}

device::Result<device::WriteReport> decode_report(json const &result, device::Values const &changes,
                                                  std::vector<device::Parameter> const &parameters) {
  json const &entries = member(result, "results");
  auto const sequence = sequence_of(result);
  if(!entries.is_array() || !sequence.has_value()) {
    return std::unexpected(malformed("a write result without results or settings_sequence"));
  }
  device::WriteReport report;
  report.settings_sequence = *sequence;
  for(auto const &entry : entries) {
    std::string const id = text_of(entry, "id");
    auto const outcome = device::outcome_from_name(text_of(entry, "outcome"));
    auto values = decode_values(json{{id, member(entry, "value")}}, parameters);
    if(!values.has_value()) {
      return std::unexpected(values.error());
    }
    if(!outcome.has_value()) {
      return std::unexpected(malformed("an unknown write outcome"));
    }
    auto value = values->empty() ? device::Value{} : std::move(values->front().second);
    report.results.push_back(
        device::WriteResult{.id = id, .outcome = outcome.value(), .value = std::move(value), .message = text_of(entry, "message")});
  }
  if(!std::ranges::equal(report.results, changes, {}, &device::WriteResult::id, &device::Values::value_type::first)) {
    return std::unexpected(malformed("a write result that does not answer the changes"));
  }
  auto changed = decode_values(member(result, "changed"), parameters);
  if(!changed.has_value()) {
    return std::unexpected(changed.error());
  }
  report.changed = std::move(*changed);
  return report;
}

device::Result<Notice> Mirror::apply(json const &message) {
  std::string const event = text_of(message, "event");
  json const &params = member(message, "params");
  if(event.empty() || !params.is_object()) {
    return std::unexpected(malformed("a message that is no event"));
  }
  if(event == "operation.done") {
    return DoneNotice{.operation = text_of(params, "operation"), .params = params};
  }
  if(event == "operation.progress") {
    return OperationNotice{.operation = text_of(params, "operation"), .fraction = fraction_of(params), .note = text_of(params, "note")};
  }
  std::string const about = text_of(params, "device");
  if(!device.empty() && about != device) {
    return Notice{};
  }
  if(event == "device.log") {
    return LogNotice{.level = level_of(text_of(params, "level")), .message = text_of(params, "message")};
  }
  if(device.empty()) {
    return Notice{}; // before device.open answered, only its log lines concern this device
  }
  if(event == "device.schema") {
    auto decoded = device::schema_from_json(member(params, "schema"));
    if(!decoded.has_value()) {
      return std::unexpected(malformed("a schema that does not decode: " + decoded.error().message));
    }
    device::Schema received = *decoded;
    // The server here computes its own spectra of IQ.
    std::erase_if(decoded->streams, [](device::Stream const &stream) { return !stream.source.empty(); });
    ++schema_events;
    if(received != received_schema) {
      received_schema = std::move(received);
      schema = std::move(*decoded);
      ++schema_version;
    }
    values.clear(); // every value follows a schema
  } else if(event == "device.values") {
    auto decoded = decode_values(member(params, "values"), schema.parameters);
    auto const sequence = sequence_of(params);
    if(!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    for(auto &[id, value] : *decoded) {
      values[id] = std::move(value);
    }
    settings_sequence = sequence.value_or(settings_sequence);
    ++values_events;
  } else if(event == "device.busy") {
    json const &busy = member(params, "busy");
    if(!busy.is_boolean()) {
      return std::unexpected(malformed("a busy state without busy"));
    }
    if(!busy.get<bool>()) {
      return BusyNotice{.until = std::nullopt, .note = {}};
    }
    // the seconds left, not `until`: the clocks of the two machines differ
    return BusyNotice{.until = end_in(member(params, "seconds")), .note = text_of(params, "note")};
  } else if(event == "device.progress") {
    return SweepNotice{.fraction = fraction_of(params), .note = text_of(params, "note")};
  } else if(event == "device.unresponsive") {
    unresponsive = !member(params, "since").is_null();
  } else if(event == "device.closed") {
    json const &reason = member(params, "reason");
    gone = device::Error{.code = device::Code::disconnected,
                         .message = reason.is_null() || text_of(reason, "code") == "cancelled" // closed on request
                                        ? std::string{"the device was closed at the server"}
                                        : "the server lost the device: " + text_of(reason, "message"),
                         .id = ""};
  }
  return Notice{}; // an event this plugin has no use for
}

} // namespace rfbench::plugins::remote
