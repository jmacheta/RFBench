// The SCPI layer of the fsh plugin (doc/plugins/fsh.md): the query, the command, the waits and the awaited reply of
// §2d, and the parsers of the replies the FSH answers (§1, §2, §3).

#include "fsh_internal.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;

namespace {

// The fields of the settings query's reply, in the order of fsh.md §2; the reply holds exactly settings_field_count
// of them, the numbers span the positions center_field to display_range_field.
constexpr std::size_t settings_field_count = 27;
constexpr std::size_t center_field = 0;
constexpr std::size_t span_field = 1;
constexpr std::size_t rbw_field = 2;
constexpr std::size_t rbw_auto_field = 3;
constexpr std::size_t vbw_field = 4;
constexpr std::size_t vbw_auto_field = 5;
constexpr std::size_t detector_field = 6;
constexpr std::size_t trace_mode_field = 7;
constexpr std::size_t sweep_count_field = 8;
constexpr std::size_t ref_level_field = 9;
constexpr std::size_t ref_level_offset_field = 10;
constexpr std::size_t attenuation_field = 11;
constexpr std::size_t attenuation_auto_field = 12;
constexpr std::size_t preamp_field = 13;
constexpr std::size_t sweep_time_field = 14;
constexpr std::size_t sweep_time_auto_field = 15;
constexpr std::size_t trigger_source_field = 16;
constexpr std::size_t trigger_slope_field = 17;
constexpr std::size_t impedance_field = 18;
constexpr std::size_t reference_field = 19;
constexpr std::size_t display_range_field = 20;
constexpr std::size_t unit_field = 21;
constexpr std::size_t freq_offset_field = 22;
constexpr std::size_t ref_position_field = 23;
constexpr std::size_t y_scale_field = 24;
constexpr std::size_t trigger_level_field = 25;
constexpr std::size_t center_step_field = 26;

// The fields of the continuous status poll's reply: the two status numbers, the reference level and the display range
// in the selected unit, the unit itself, the three GPS state values, and the trigger source, slope, impedance and
// reference source (fsh.md §2d step 1).
constexpr std::size_t poll_field_count = 12;
constexpr std::size_t poll_number_count = 8;
// The poll's reply fields by name: the unit, the trigger source, the slope and the reference.
constexpr std::size_t poll_unit_field = 4;
constexpr std::size_t poll_trigger_source_field = 8;
constexpr std::size_t poll_trigger_slope_field = 9;
constexpr std::size_t poll_reference_field = 11;
// The numbers array's indices of the three GPS state values: the receiver, the connection and the correction.
constexpr std::size_t poll_gps_receiver_number = 4;
constexpr std::size_t poll_gps_connected_number = 5;
constexpr std::size_t poll_gps_correction_number = 6;
// The numbers array's index of the impedance.
constexpr std::size_t poll_impedance_number = 7;
// The two numbers of a `STAT:QUES?;:STAT:QUES:POW?` reply (fsh.md §2d).
constexpr std::size_t status_number_count = 2;

// The degrees-minutes-seconds conversion of a coordinate (fsh.md §2b step 7).
constexpr double seconds_per_minute = 60;
constexpr double seconds_per_hour = 3600;

// The fields of the network analyzer settings query's reply (fsh.md §2): eleven values, nine of them numbers —
// fields 1–6, 9, 10 and 11 — and the poll holds the two status numbers before them.
constexpr std::size_t nan_field_count = 11;
constexpr std::size_t nan_poll_field_count = 13;
constexpr std::array<std::size_t, 9> nan_number_fields{0, 1, 2, 3, 4, 5, 8, 9, 10};
// The reply's fields by name: the trace mode (field 7) and the S-parameter (field 8).
constexpr std::size_t nan_trace_mode_field = 6;
constexpr std::size_t nan_s_parameter_field = 7;
// The numbers array's indices of the sweep count (field 6), the tracking generator's level (field 9) and the user
// calibration (field 10).
constexpr std::size_t nan_sweep_count_number = 5;
constexpr std::size_t nan_tg_level_number = 6;
constexpr std::size_t nan_user_calibration_number = 7;
// The four S-parameter names field 8 answers on an instrument whose port allows them (fsh.md §2, M35).
constexpr std::array<std::string_view, 4> nan_s_parameters{"S11", "S21", "S12", "S22"};

// The fields of the position line's reply (fsh.md §2b step 7).
constexpr std::size_t gps_position_field_count = 6;

// The `MMEM:CAT?` reply: the two disk numbers, then nine fields per file (fsh.md §3).
constexpr std::size_t disk_number_fields = 2;
constexpr std::size_t catalog_file_fields = 9;

// The reply of `TRAC:DATA? TRACE1` in FORM REAL,32: the `#4` header with its four digits, the levels, the `\n`.
constexpr std::size_t real32_header_bytes = 6;
constexpr std::size_t real32_data_bytes = 2524;
constexpr std::size_t real32_reply_bytes = real32_header_bytes + real32_data_bytes + 1;
constexpr std::size_t real32_float_bytes = 4; // one float32 level

// The charge `SYST:POW:STAT?` answers when no battery is in the FSH (99.1e+36, v1).
constexpr double battery_absent_charge = 9.9e37;

// The five quality names of the manual with the choice id each lands on (fsh.md §3, §4); the reply matches a name
// when it is a case-insensitive prefix of at least three letters of it.
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> qualities{
    {{"INSufficient", "insufficient"}, {"LOW", "low"}, {"MEDium", "medium"}, {"HIGh", "high"}, {"EXCellent", "excellent"}}};

std::string lower(std::string_view text) {
  std::string out{text};
  std::ranges::transform(out, out.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return out;
}

// The choice id a quality reply lands on, nullopt when it matches none of the manual's names (fsh.md §3).
std::optional<std::string_view> match_quality(std::string_view reply) {
  auto const given = lower(trim(reply));
  if (given.size() < 3) {
    return std::nullopt;
  }
  for (auto const &[name, id] : qualities) {
    if (lower(name).starts_with(given)) {
      return id;
    }
  }
  return std::nullopt;
}

// One coordinate as the degrees-minutes-seconds the FSH answers: `<sign><degrees>,<minutes>,<seconds>`, the sign
// optional, in decimal degrees (fsh.md §2b step 7).
std::optional<double> parse_coordinate(std::string_view field) {
  auto const parts = split(field, ',');
  if (parts.size() != 3) {
    return std::nullopt;
  }
  double sign = 1;
  std::string_view degrees = parts[0];
  if (degrees.starts_with('-')) {
    sign = -1;
    degrees.remove_prefix(1);
  }
  auto const degrees_value = parse_number(degrees);
  auto const minutes = parse_number(parts[1]);
  auto const seconds = parse_number(parts[2]);
  if (!degrees_value.has_value() || !minutes.has_value() || !seconds.has_value()) {
    return std::nullopt;
  }
  return sign * (*degrees_value + (*minutes / seconds_per_minute) + (*seconds / seconds_per_hour));
}

// The flags of two questionable-status numbers (§2d); the status poll and the single measurement share it. A number
// outside the 32-bit register range is a device error, not a value to convert.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) the two numbers are the questionable and the power status; their names say which is which at both calls
Result<FshFlags> flags_of(double questionable_number, double power_number) {
  constexpr double register_limit = 4294967295.0;
  auto const in_range = [](double number) { return number >= 0 && number <= register_limit; }; // false for NaN
  if (!in_range(questionable_number) || !in_range(power_number)) {
    return std::unexpected(device_error("a status number is outside the 32-bit register range"));
  }
  auto const questionable = static_cast<std::uint32_t>(questionable_number);
  auto const power = static_cast<std::uint32_t>(power_number);
  return FshFlags{.uncalibrated = (questionable & ((1U << 10U) | (1U << 4U))) != 0,
                  .overload = (power & (1U << 2U)) != 0};
}

} // namespace

Result<std::string> FshDevice::ask(std::string_view query) {
  auto reply = scpi.query(query);
  if (!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  return *std::move(reply);
}

Result<void> FshDevice::send(std::string_view command) {
  if (auto const sent = scpi.command(command); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  return {};
}

Result<void> FshDevice::stopped(Progress &progress) {
  if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
    return cancelled("the call was ended");
  }
  return {};
}

// Waits in slices of at most 50 ms, checking for a stop between them (§2b).
Result<void> FshDevice::wait_for(Progress &progress, std::chrono::steady_clock::duration duration) {
  auto const end = std::chrono::steady_clock::now() + duration;
  for (;;) {
    if (auto const ok = stopped(progress); !ok.has_value()) {
      return ok;
    }
    auto const left = end - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) {
      return {};
    }
    std::this_thread::sleep_for(std::min<SteadyTime::duration>(left, slice));
  }
}

// Reads the reply of an awaited query and keeps it for acquire (§2c).
Result<void> FshDevice::settle(Progress &progress) {
  while (awaiting != Await::none && !reply.has_value()) {
    if (auto const ok = stopped(progress); !ok.has_value()) {
      return ok;
    }
    auto const got = scpi.read_reply(slice);
    if (got.has_value()) {
      reply = *got;
    } else if (got.error().status == transport::Status::timeout) {
      if (std::chrono::steady_clock::now() - await_since >= reply_limit) {
        abandon_reply();
        return std::unexpected(Error{.code = Code::timeout, .message = "fsh: no reply within 5 s", .id = ""});
      }
    } else {
      return std::unexpected(lift(got.error()));
    }
  }
  return {};
}

// What an abandoned awaited reply leaves of the measurement (§2d): *ESR? may still be running, so the measurement is
// lost and step_lost polls it to its end; once the flags or the trace were asked for, bit 0 is cleared and the next
// acquire starts a new measurement.
void FshDevice::abandon_reply() {
  if (std::exchange(awaiting, Await::none) == Await::esr) {
    if (pending.has_value()) {
      pending->lost = true;
    }
  } else {
    pending.reset();
  }
}

Result<FshLocator> parse_fsh_locator(std::string_view locator) {
  auto const colon = locator.find(':');
  auto const host = locator.substr(0, colon);
  if (host.empty()) {
    return std::unexpected(invalid("the address has no host"));
  }
  FshLocator out{.host = std::string{host}, .port = default_port};
  if (colon == std::string_view::npos) {
    return out;
  }
  auto const port = locator.substr(colon + 1);
  if (port.contains(':')) {
    return std::unexpected(invalid("the address has a second ':' after the port"));
  }
  unsigned value = 0;
  auto const [end, ec] = std::from_chars(port.data(), port.data() + port.size(), value);
  if (port.empty() || ec != std::errc{} || end != port.data() + port.size() || value < 1 || value > 65535) {
    return std::unexpected(invalid("the port '" + std::string{port} + "' is not a number from 1 to 65535"));
  }
  out.port = static_cast<std::uint16_t>(value);
  return out;
}

bool is_fsh_idn(std::string_view reply) { return read_idn(reply).has_value(); }

Result<FshSettings> parse_fsh_settings(std::string_view reply) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected{device_error(why + ": '" + std::string{reply} + "'")};
  };
  auto const parts = split(reply, ';');
  if (parts.size() != settings_field_count) {
    return bad("the settings reply has " + std::to_string(parts.size()) + " fields, not 27");
  }
  std::array<double, center_step_field + 1> numbers{};
  for (std::size_t const field : {center_field, span_field, rbw_field, rbw_auto_field, vbw_field, vbw_auto_field,
                                  sweep_count_field, ref_level_field, ref_level_offset_field, attenuation_field,
                                  attenuation_auto_field, preamp_field, sweep_time_field, sweep_time_auto_field,
                                  impedance_field, display_range_field, freq_offset_field, ref_position_field,
                                  trigger_level_field, center_step_field}) {
    auto const value = parse_number(parts[field]);
    if (!value.has_value()) {
      return bad("field " + std::to_string(field + 1) + " of the settings reply is no number");
    }
    numbers[field] = *value;
  }
  auto const holds = [&](std::size_t field, std::initializer_list<std::string_view> names) {
    return std::ranges::find(names, parts[field]) != names.end();
  };
  if (!find_name(detectors, parts[detector_field]).has_value()) {
    return bad("field 7 of the settings reply is no detector");
  }
  if (!find_name(trace_modes, parts[trace_mode_field]).has_value()) {
    return bad("field 8 of the settings reply is no trace mode");
  }
  if (!holds(trigger_source_field, {"IMM", "EXT", "INT", "VID"}) || !holds(trigger_slope_field, {"POS", "NEG"}) ||
      !holds(reference_field, {"INT", "EXT"})) {
    return bad("field 17, 18 or 20 of the settings reply is not a known name");
  }
  if (!find_name(units, parts[unit_field]).has_value()) {
    return bad("field 22 of the settings reply is no unit of the manual's list");
  }
  if (!find_name(display_scales, parts[y_scale_field]).has_value()) {
    return bad("field 25 of the settings reply is no Y scale");
  }
  FshSettings parsed;
  parsed.center_hz = numbers[center_field];
  parsed.span_hz = numbers[span_field];
  parsed.rbw_hz = numbers[rbw_field];
  parsed.rbw_auto = numbers[rbw_auto_field] != 0;
  parsed.vbw_hz = numbers[vbw_field];
  parsed.vbw_auto = numbers[vbw_auto_field] != 0;
  parsed.detector = std::string{parts[detector_field]};
  parsed.trace_mode = std::string{parts[trace_mode_field]};
  parsed.sweep_count = std::llround(numbers[sweep_count_field]);
  parsed.ref_level = numbers[ref_level_field];
  parsed.ref_level_offset_db = numbers[ref_level_offset_field];
  parsed.display_range_db = numbers[display_range_field];
  parsed.attenuation_db = numbers[attenuation_field];
  parsed.attenuation_auto = numbers[attenuation_auto_field] != 0;
  parsed.preamp = numbers[preamp_field] != 0;
  parsed.sweep_time_s = numbers[sweep_time_field];
  parsed.sweep_time_auto = numbers[sweep_time_auto_field] != 0;
  parsed.trigger_source = std::string{parts[trigger_source_field]};
  parsed.trigger_slope = std::string{parts[trigger_slope_field]};
  parsed.impedance_ohm = numbers[impedance_field];
  parsed.reference = std::string{parts[reference_field]};
  parsed.unit = std::string{parts[unit_field]};
  parsed.freq_offset_hz = numbers[freq_offset_field];
  parsed.ref_position_pct = numbers[ref_position_field];
  parsed.y_scale = std::string{parts[y_scale_field]};
  parsed.trigger_level_pct = numbers[trigger_level_field];
  parsed.center_step_hz = numbers[center_step_field];
  return parsed;
}

Result<FshPoll> parse_fsh_poll(std::string_view reply) {
  auto const parts = split(reply, ';');
  if (parts.size() != poll_field_count) {
    return std::unexpected(device_error("the status poll reply has " + std::to_string(parts.size()) +
                                        " fields, not 12: '" + std::string{reply} + "'"));
  }
  // The reply holds eight numbers — the two status numbers, the reference level, the display range, the three GPS
  // state values and the impedance — and the unit and the three names between them (fsh.md §2d step 1).
  constexpr std::array<std::size_t, poll_number_count> number_fields{0, 1, 2, 3, 5, 6, 7, 10};
  std::array<double, poll_number_count> numbers{};
  for (std::size_t const index : iota(std::size_t{0}, poll_number_count)) {
    auto const field = number_fields[index];
    auto const value = parse_number(parts[field]);
    if (!value.has_value() || (field < 2 && *value < 0)) {
      return std::unexpected(device_error("the status poll reply's field " + std::to_string(field + 1) +
                                          " is no number: '" + std::string{reply} + "'"));
    }
    numbers[index] = *value;
  }
  if (!find_name(units, parts[poll_unit_field]).has_value()) {
    return std::unexpected(device_error("the status poll reply's field 5 is no unit: '" + std::string{reply} + "'"));
  }
  if (!find_name(trigger_sources, parts[poll_trigger_source_field]).has_value() ||
      !find_name(trigger_slopes, parts[poll_trigger_slope_field]).has_value() ||
      !find_name(reference_sources, parts[poll_reference_field]).has_value()) {
    return std::unexpected(device_error("the status poll reply's field 9, 10 or 12 is not a known name: '" +
                                        std::string{reply} + "'"));
  }
  // The two GPS state numbers hold 0 or 1.
  for (std::size_t const index : {poll_gps_receiver_number, poll_gps_connected_number}) {
    if (numbers[index] < 0 || numbers[index] > 1) {
      return std::unexpected(device_error("the status poll reply's GPS state field is not 0 or 1: '" +
                                          std::string{reply} + "'"));
    }
  }
  auto const flags = flags_of(numbers[0], numbers[1]);
  if (!flags.has_value()) {
    return std::unexpected(flags.error());
  }
  return FshPoll{.flags = *flags, .ref_level = numbers[2], .display_range_db = numbers[3],
                 .unit = std::string{parts[poll_unit_field]}, .gps_receiver = numbers[poll_gps_receiver_number] != 0,
                 .gps_connected = numbers[poll_gps_connected_number] != 0,
                 .gps_correction = numbers[poll_gps_correction_number],
                 .trigger_source = std::string{parts[poll_trigger_source_field]},
                 .trigger_slope = std::string{parts[poll_trigger_slope_field]},
                 .impedance_ohm = numbers[poll_impedance_number],
                 .reference = std::string{parts[poll_reference_field]}};
}

namespace {

// The eleven settings fields of a reply's parts, with the refusals of fsh.md §2; the status poll feeds them the parts
// after its two status numbers, so the messages name the settings' fields.
Result<FshNanSettings> nan_settings_from(std::string_view reply, std::span<std::string_view const> parts) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected{device_error(why + ": '" + std::string{reply} + "'")};
  };
  if (parts.size() != nan_field_count) {
    return bad("the network analyzer settings reply has " + std::to_string(parts.size()) + " fields, not 11");
  }
  std::array<double, nan_number_fields.size()> numbers{};
  for (std::size_t const index : iota(std::size_t{0}, numbers.size())) {
    auto const field = nan_number_fields[index];
    auto const value = parse_number(parts[field]);
    if (!value.has_value()) {
      return bad("field " + std::to_string(field + 1) + " of the network analyzer settings reply is no number");
    }
    numbers[index] = *value;
  }
  if (!find_name(trace_modes, parts[nan_trace_mode_field]).has_value()) {
    return bad("field 7 of the network analyzer settings reply is no trace mode");
  }
  if (std::ranges::find(nan_s_parameters, parts[nan_s_parameter_field]) == nan_s_parameters.end()) {
    return bad("field 8 of the network analyzer settings reply is no S-parameter");
  }
  if (numbers[nan_user_calibration_number] != 0 && numbers[nan_user_calibration_number] != 1) { // field 10
    return bad("field 10 of the network analyzer settings reply is not 0 or 1");
  }
  if (numbers[8] != 0 && numbers[8] != 1) { // field 11, the continuous sweep
    return bad("field 11 of the network analyzer settings reply is not 0 or 1");
  }
  FshNanSettings parsed;
  parsed.center_hz = numbers[0];
  parsed.span_hz = numbers[1];
  parsed.if_bandwidth_hz = numbers[2];
  parsed.sweep_time_s = numbers[3];
  parsed.sweep_time_auto = numbers[4] != 0;
  parsed.sweep_count = std::llround(numbers[nan_sweep_count_number]);
  parsed.trace_mode = std::string{parts[nan_trace_mode_field]};
  parsed.s_parameter = std::string{parts[nan_s_parameter_field]};
  parsed.tg_level_dbm = numbers[nan_tg_level_number];
  parsed.user_calibration = numbers[nan_user_calibration_number] != 0;
  parsed.continuous = numbers[8] != 0;
  return parsed;
}

} // namespace

Result<FshNanSettings> parse_fsh_nan_settings(std::string_view reply) {
  auto const parts = split(reply, ';');
  if (parts.size() != nan_field_count) {
    return std::unexpected(device_error("the network analyzer settings reply has " + std::to_string(parts.size()) +
                                        " fields, not 11: '" + std::string{reply} + "'"));
  }
  return nan_settings_from(reply, std::span<std::string_view const>{parts});
}

Result<FshNanPoll> parse_fsh_nan_poll(std::string_view reply) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected{device_error(why + ": '" + std::string{reply} + "'")};
  };
  auto const parts = split(reply, ';');
  if (parts.size() != nan_poll_field_count) {
    return bad("the network analyzer status poll reply has " + std::to_string(parts.size()) + " fields, not 13");
  }
  std::array<double, 2> status{};
  for (std::size_t const field : iota(std::size_t{0}, status.size())) {
    auto const value = parse_number(parts[field]);
    if (!value.has_value() || *value < 0) {
      return bad("the network analyzer status poll reply's status is not two numbers");
    }
    status[field] = *value;
  }
  auto const flags = flags_of(status[0], status[1]);
  if (!flags.has_value()) {
    return std::unexpected(flags.error());
  }
  auto const settings = nan_settings_from(reply, std::span<std::string_view const>{parts}.subspan(2));
  if (!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  return FshNanPoll{.flags = *flags, .settings = *settings};
}

Result<FshGpsState> parse_fsh_gps_state(std::string_view reply) {
  auto const parts = split(reply, ';');
  if (parts.size() != 3) {
    return std::unexpected(device_error("the GPS state reply has " + std::to_string(parts.size()) +
                                        " fields, not 3: '" + std::string{reply} + "'"));
  }
  auto const flag = [&](std::size_t field, std::string_view what) -> Result<bool> {
    auto const value = parse_number(parts[field]);
    if (!value.has_value() || (*value != 0 && *value != 1)) {
      return std::unexpected(device_error("the GPS state reply's " + std::string{what} +
                                          " is not 0 or 1: '" + std::string{reply} + "'"));
    }
    return *value != 0;
  };
  auto const receiver = flag(0, "receiver state");
  if (!receiver.has_value()) {
    return std::unexpected(receiver.error());
  }
  auto const connected = flag(1, "connection");
  if (!connected.has_value()) {
    return std::unexpected(connected.error());
  }
  auto const correction = parse_number(parts[2]);
  if (!correction.has_value()) {
    return std::unexpected(device_error("the GPS state reply's field 3 is no number: '" + std::string{reply} + "'"));
  }
  return FshGpsState{.receiver = *receiver, .connected = *connected, .correction = *correction};
}

Result<FshGpsPosition> parse_fsh_gps_position(std::string_view reply) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected(device_error(why + ": '" + std::string{reply} + "'"));
  };
  auto const parts = split(reply, ';');
  if (parts.size() != gps_position_field_count) {
    return bad("the position reply has " + std::to_string(parts.size()) + " fields, not 6");
  }
  auto const valid = parse_number(parts[0]);
  if (!valid.has_value() || (*valid != 0 && *valid != 1)) {
    return bad("field 1 of the position reply is no 0 or 1");
  }
  auto const quality = match_quality(parts[5]);
  if (!quality.has_value()) {
    return bad("field 6 of the position reply is no quality of the manual's list");
  }
  auto const latitude = parse_coordinate(parts[1]);
  auto const longitude = parse_coordinate(parts[2]);
  if (!latitude.has_value() || !longitude.has_value()) {
    return bad("the position reply holds no coordinate in its degrees-minutes-seconds shape");
  }
  auto const altitude = parse_number(parts[3]);
  if (!altitude.has_value()) {
    return bad("field 4 of the position reply is no number");
  }
  auto const satellites = parse_number(parts[4]);
  if (!satellites.has_value()) {
    return bad("field 5 of the position reply is no number");
  }
  FshGpsPosition position;
  position.valid = *valid != 0;
  if (!position.valid) {
    return position; // the zeros of the placeholder reply are no position; `fix` stays the default `none` (fsh.md §3)
  }
  position.fix = std::string{*quality};
  position.latitude = latitude;
  position.longitude = longitude;
  position.altitude = altitude;
  position.satellites = std::llround(*satellites);
  return position;
}

Result<FshFlags> fsh_flags(std::string_view reply) {
  auto const parts = split(reply, ';');
  std::array<double, status_number_count> numbers{};
  if (parts.size() != status_number_count) {
    return std::unexpected(device_error("the status reply is not two numbers: '" + std::string{reply} + "'"));
  }
  for (std::size_t const field : iota(std::size_t{0}, status_number_count)) {
    auto const value = parse_number(parts[field]);
    if (!value.has_value() || *value < 0) {
      return std::unexpected(device_error("the status reply is not two numbers: '" + std::string{reply} + "'"));
    }
    numbers[field] = *value;
  }
  return flags_of(numbers[0], numbers[1]);
}

Result<std::vector<float>> parse_fsh_trace(std::string_view reply) {
  std::vector<float> levels;
  levels.reserve(trace_points);
  for (auto const part : split(reply, ',')) {
    auto const value = parse_number(part);
    if (!value.has_value()) {
      return std::unexpected(device_error("the trace holds '" + std::string{part} + "', no number"));
    }
    levels.push_back(static_cast<float>(*value));
  }
  if (levels.size() != static_cast<std::size_t>(trace_points)) {
    return std::unexpected(device_error("the trace has " + std::to_string(levels.size()) + " values, not 631"));
  }
  return levels;
}

Result<std::vector<float>> parse_fsh_real32_trace(std::string_view reply) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected(device_error(why + ": the REAL,32 trace reply is no IEEE block #4 of 2524 bytes"));
  };
  if (reply.size() != real32_reply_bytes) {
    return bad("the reply has " + std::to_string(reply.size()) + " bytes, not 2531");
  }
  if (!reply.starts_with("#4")) {
    return bad("the reply does not start with #4");
  }
  std::size_t count = 0;
  for (std::size_t const digit : iota(std::size_t{2}, real32_header_bytes)) {
    if (reply[digit] < '0' || reply[digit] > '9') {
      return bad("the reply's header holds no four digits");
    }
    count = (count * 10) + static_cast<std::size_t>(reply[digit] - '0');
  }
  if (count != real32_data_bytes) {
    return bad("the header names " + std::to_string(count) + " bytes, not 2524");
  }
  std::vector<float> levels;
  levels.reserve(trace_points);
  for (std::size_t const point : iota(std::size_t{0}, static_cast<std::size_t>(trace_points))) {
    std::size_t const offset = real32_header_bytes + (point * real32_float_bytes);
    // The four bytes of one float32, little endian, as one 32-bit number.
    std::uint32_t bits = 0;
    for (std::size_t const byte : iota(std::size_t{0}, real32_float_bytes)) {
      bits |= static_cast<std::uint32_t>(static_cast<unsigned char>(reply[offset + byte])) << (byte * 8);
    }
    levels.push_back(std::bit_cast<float>(bits));
  }
  return levels;
}

Result<std::optional<double>> parse_fsh_charge(std::string_view reply) {
  auto const value = parse_number(reply);
  if (!value.has_value()) {
    return std::unexpected(device_error("SYST:POW:STAT? answers '" + std::string{reply} + "'"));
  }
  if (*value > battery_absent_charge) {
    return std::optional<double>{};
  }
  if (*value < 0 || *value > 100) {
    return std::unexpected(device_error("SYST:POW:STAT? answers " + std::string{reply} + ", outside 0-100"));
  }
  return value;
}

Result<std::vector<FshTransducerFile>> parse_fsh_transducer_catalog(std::string_view reply) {
  auto const bad = [&](std::string const &why) {
    return std::unexpected(device_error(why + ": '" + std::string{reply} + "'"));
  };
  auto const parts = split(reply, ',');
  if (parts.size() < disk_number_fields) {
    return bad("the catalog reply has " + std::to_string(parts.size()) + " fields, not the two disk numbers and the files");
  }
  if ((parts.size() - disk_number_fields) % catalog_file_fields != 0) {
    return bad("the catalog reply holds " + std::to_string(parts.size() - disk_number_fields) +
               " fields after the disk numbers, not a multiple of nine");
  }
  std::vector<FshTransducerFile> files;
  for (std::size_t const file : iota(std::size_t{0}, (parts.size() - disk_number_fields) / catalog_file_fields)) {
    std::size_t const field = disk_number_fields + (file * catalog_file_fields);
    if (!parse_number(parts[field + 2]).has_value()) {
      return bad("the file '" + std::string{parts[field]} + "' holds '" + std::string{parts[field + 2]} + "', no size");
    }
    files.push_back(FshTransducerFile{.name = std::string{parts[field]}, .extension = std::string{parts[field + 1]}});
  }
  return files;
}

} // namespace rfbench::plugins::fsh