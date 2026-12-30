#include "esr_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr std::ptrdiff_t columns_per_peak = 3; // frequency, level, distance to the limit line

/** After SCAN<n>: start to input, in the order of ScanRange. */
constexpr std::array<std::string_view, 10> range_queries{
    {"STAR", "STOP", "STEP", "BAND:RES", "TIME", "INP:ATT", "INP:ATT:AUTO", "INP:GAIN", "INP:GAIN:AUTO", "INP:TYPE"}};
enum class RangeColumn : std::uint8_t { start, stop, step, rbw, time, attenuation, attenuation_auto, preamp, preamp_auto, input };

bool is_on(std::string_view reply) { return reply == "1" || reply == "ON"; }

std::string switch_id(bool automatic, bool switched_on) {
  if(automatic) {
    return "auto";
  }
  return switched_on ? "on" : "off";
}

} // namespace

std::string EsrDevice::held_text(std::string_view id) const {
  auto const found = held.find(id);
  auto const *const text = found == held.end() ? nullptr : std::get_if<std::string>(&found->second);
  return text == nullptr ? std::string{} : *text;
}

double EsrDevice::held_number(std::string_view id, double otherwise) const {
  auto const found = held.find(id);
  return found == held.end() ? otherwise : as_number(found->second).value_or(otherwise);
}

bool EsrDevice::in_force(Setting const &setting) const {
  if(!setting.when.has_value()) {
    return true;
  }
  auto const found = held.find(setting.when->id);
  if(found == held.end()) {
    return false;
  }
  auto const *const flag = std::get_if<bool>(&found->second);
  return flag != nullptr ? *flag == (setting.when->value == "true") : same_value(found->second, Value{setting.when->value});
}

double EsrDevice::grid_height(Setting const &setting) const {
  constexpr double usual_db = 100;
  return setting.from_bottom ? held_number("display.range", usual_db) : 0;
}

std::string EsrDevice::unit() const {
  std::string const id = held_text("unit.power");
  if(id.empty()) {
    return "dBm";
  }
  std::string const scpi = scpi_of({}, id);
  return std::string{unit_symbol(scpi).value_or(id)};
}

std::vector<std::size_t> EsrDevice::shown_traces() const {
  return iota(std::size_t{1}, max_traces + 1) | std::views::filter([this](std::size_t trace) {
           auto const found = held.find(std::format("trace[{}].enabled", trace));
           return trace == 1 || (found != held.end() && same_value(found->second, Value{true}));
         }) |
         std::ranges::to<std::vector>();
}

ScanLimits EsrDevice::scan_limits() const {
  constexpr int highest_db = 75;
  constexpr int step_db = 5;
  auto const plain = [](std::string id, std::string label) { return Choice{.id = std::move(id), .label = std::move(label), .tag_value = ""}; };
  // before the first range: as the receiver itself has the setting
  auto const answered = [this](RangeColumn column, std::string_view receiver_id) {
    return range_columns.empty() ? held.contains(receiver_id) : range_columns[std::to_underlying(column)];
  };
  ScanLimits limits;
  // NOLINTBEGIN(readability-magic-numbers): the instrument's values
  limits.frequency = {.min = 10, .max = identity.max_frequency_hz, .step = 0};
  limits.time = {.min = 1e-5, .max = 100, .step = 0};
  limits.rbws = {10, 30, 100, 200, 300, 1e3, 3e3, 9e3, 10e3, 30e3, 100e3, 120e3, 300e3, 1e6, 3e6, 10e6};
  // NOLINTEND(readability-magic-numbers)
  limits.max_ranges = max_ranges;
  if(answered(RangeColumn::attenuation, "receiver.attenuation")) {
    if(answered(RangeColumn::attenuation_auto, "receiver.attenuation.auto")) {
      limits.attenuation.push_back(plain("auto", "Auto"));
    }
    for(int decibels = 0; decibels <= highest_db; decibels += step_db) {
      limits.attenuation.push_back(plain(std::to_string(decibels), std::format("{} dB", decibels)));
    }
  }
  if(answered(RangeColumn::preamp, "receiver.preamp")) {
    limits.preamp = {plain("off", "Off"), plain("on", "On")};
    if(answered(RangeColumn::preamp_auto, "receiver.preamp.auto")) {
      limits.preamp.push_back(plain("auto", "Auto"));
    }
  }
  if(answered(RangeColumn::input, "receiver.input")) {
    limits.input = {plain("1", "Input 1"), plain("2", "Input 2")};
  }
  return limits;
}

Values EsrDevice::values() const {
  Values all = {{"mode", mode},         {"info.model", identity.model}, {"info.serial", identity.serial}, {"info.firmware", identity.firmware},
                {"options", installed}, {"continuous", continuous}};
  for(auto const &setting : tables.at(mode)) {
    if(setting.answers == true && in_force(setting) && held.contains(setting.id)) { // none held after a mode half read
      Value value = held.at(setting.id);
      if(setting.from_bottom) {
        value = as_number(value).value_or(0) + grid_height(setting);
      }
      all.emplace_back(setting.id, std::move(value));
    }
  }
  if(receiving()) {
    for(auto const &[index, detector] : enumerate(levels)) {
      all.emplace_back(std::format("level[{}].detector", index + 1), detector);
    }
    all.emplace_back("scan.ranges", to_table(ranges, scan_limits()));
    all.emplace_back("scan.peaks", list_table(peaks, false));
    all.emplace_back("scan.final", list_table(finals, true));
  }
  return all;
}

EsrDevice::News EsrDevice::take_news() {
  News news;
  Values now = values();
  Schema schema_now = schema();
  bool shapes = false;
  for(auto const &[id, value] : now) {
    Value const *const old_value = find_value(told, id);
    if(old_value == nullptr || !same_value(value, *old_value)) {
      Parameter const *const parameter = find_parameter(schema_now.parameters, id);
      shapes = shapes || (parameter != nullptr && parameter->shapes_data);
      news.values.emplace_back(id, value);
    }
  }
  news.schema = schema_now != told_schema;
  told = std::move(now);
  told_schema = std::move(schema_now);
  if(shapes) {
    ++sequence;
  }
  return news;
}

Result<void> EsrDevice::read_mode() {
  auto const reply = ask("INST?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::string name = id_of({}, *reply);
  std::erase_if(name, [](char character) { return character == '\'' || character == '"'; });
  std::string found;
  if(name.starts_with("rec")) {
    found = receiver_mode;
  } else if(name.starts_with("san") || name.starts_with("spectrum")) {
    found = analyzer_mode;
  } else {
    return fail(Code::device_error, std::format("it is in the mode '{}'; switch it to Receiver or Spectrum", *reply), "mode");
  }
  if(found != mode) {
    mode = std::move(found);
    held.clear();
    taken = false;
    readings_refused = false;
    lists_due = true;
    if(!tables.contains(mode)) {
      tables.emplace(mode, settings_of(mode, identity.max_frequency_hz));
    }
    auto const running = ask(init_command() + ":CONT?");
    if(!running.has_value() && running.error().code != Code::device_error) {
      return std::unexpected(running.error());
    }
    found_continuous = running.has_value() && is_on(*running);
  }
  return {};
}

/** Reads the instrument again; a running measurement of other settings ends. */
Result<void> EsrDevice::reread() {
  Values const before = values();
  if(auto const done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
    return done;
  }
  Schema const current_schema = schema();
  auto const shaping = [&current_schema](auto const &entry) {
    Parameter const *const parameter = find_parameter(current_schema.parameters, entry.first);
    return entry.first == "mode" || (parameter != nullptr && parameter->shapes_data);
  };
  if(std::ranges::any_of(changed_since(before, values()), shaping)) {
    abort_measurement();
  }
  return {};
}

/** Everything the current mode has, from the instrument. */
Result<void> EsrDevice::refresh() {
  return read_settings(false)
      .and_then([this] { return read_settings(true); })
      .and_then([this]() -> Result<void> { return receiving() ? read_levels() : Result<void>{}; })
      .and_then([this]() -> Result<void> { return receiving() ? read_ranges() : Result<void>{}; })
      .and_then([this]() -> Result<void> { return receiving() && std::exchange(lists_due, false) ? read_lists() : Result<void>{}; });
}

/** Once more when the instrument no longer answers one of the line. */
Result<void> EsrDevice::read_settings(bool conditional) {
  auto const done = read_line(conditional);
  return done.has_value() || done.error().code != Code::device_error ? done : read_line(conditional);
}

/** The known ones in one line; one never asked before alone, because a refused query leaves no reply. */
Result<void> EsrDevice::read_line(bool conditional) {
  std::vector<Setting *> asked;
  std::string line;
  for(auto &setting : tables.at(mode)) {
    if(setting.when.has_value() != conditional || setting.answers == false || !in_force(setting)) {
      continue;
    }
    if(!setting.answers.has_value()) {
      if(current != nullptr) {
        current->report(std::numeric_limits<double>::quiet_NaN(), "reading settings");
      }
      auto const reply = ask(setting.command + "?");
      if(!reply.has_value() && reply.error().code != Code::device_error) {
        return std::unexpected(reply.error());
      }
      setting.answers = reply.has_value();
      if(!reply.has_value()) {
        host.log(Level::info, std::format("esr: {} is left out: {}", setting.id, reply.error().message));
        continue;
      }
    }
    line += std::format("{}{}?", line.empty() ? "" : ";:", setting.command);
    asked.push_back(&setting);
  }
  if(asked.empty()) {
    return {};
  }
  auto const forget = [&asked] { // each is asked alone next time, which finds the refused one
    for(Setting *const setting : asked) {
      setting->answers.reset();
    }
  };
  auto const reply = ask(line);
  if(!reply.has_value()) {
    if(reply.error().code == Code::device_error) {
      forget();
    }
    return std::unexpected(reply.error());
  }
  auto const parts = split(*reply, ';');
  if(parts.size() != asked.size()) {
    forget();
    if(auto const refused = scpi.check_errors(); !refused.has_value()) { // left in the queue it would fail the next command
      return std::unexpected(to_device_error(refused.error()));
    }
    return fail(Code::device_error, std::format("{} replies to {} queries: '{}'", parts.size(), asked.size(), *reply));
  }
  for(auto const &[index, setting] : enumerate(asked)) {
    auto value = value_of(*setting, parts[static_cast<std::size_t>(index)]);
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    held.insert_or_assign(setting->id, *std::move(value));
  }
  return {};
}

Result<void> EsrDevice::read_levels() {
  auto const reply = ask("DET:REC?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::vector<std::string> found;
  for(auto const part : split(*reply, ',')) {
    if(!part.empty() && found.size() < max_levels) {
      found.push_back(id_of(receiver_detectors(), part));
    }
  }
  // TRAC? SINGLE answers in the order of the table, whatever the order they were set in.
  std::ranges::stable_sort(
      found, {}, [](std::string const &id) { return std::ranges::find(receiver_detectors(), id, &Token::id) - receiver_detectors().begin(); });
  found.resize(max_levels, "off");
  std::ranges::copy(found, levels.begin());
  return {};
}

Result<void> EsrDevice::probe_range_columns() {
  std::vector<bool> answered;
  for(auto const column : range_queries) {
    auto const reply = ask(std::format("SCAN1:{}?", column));
    if(!reply.has_value() && reply.error().code != Code::device_error) {
      return std::unexpected(reply.error());
    }
    answered.push_back(reply.has_value());
  }
  range_columns = std::move(answered);
  return {};
}

Result<ScanRange> EsrDevice::read_range(int number) {
  RFBENCH_ASSERT(range_columns.size() == range_queries.size());
  std::string line;
  for(auto const &[column, query] : enumerate(range_queries)) {
    if(range_columns[static_cast<std::size_t>(column)]) {
      line += std::format("{}SCAN{}:{}?", line.empty() ? "" : ";:", number, query);
    }
  }
  auto const reply = ask(line);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::array<std::string_view, range_queries.size()> cells{};
  auto const parts = split(*reply, ';');
  if(std::cmp_not_equal(parts.size(), std::ranges::count(range_columns, true))) {
    return fail(Code::device_error, std::format("range {} has other columns than asked: '{}'", number, *reply), "scan.ranges");
  }
  std::size_t next = 0;
  for(auto const column : iota(std::size_t{0}, cells.size())) {
    if(!range_columns[column]) {
      continue;
    }
    cells.at(column) = parts[next++];
    bool const numeric = column <= std::to_underlying(RangeColumn::attenuation);
    if(numeric && !parse_number(cells.at(column)).has_value()) {
      return fail(Code::device_error, std::format("range {} holds '{}', no number", number, cells.at(column)), "scan.ranges");
    }
  }
  auto const text = [&cells](RangeColumn column) { return cells.at(std::to_underlying(column)); };
  auto const value = [&text](RangeColumn column) { return parse_number(text(column)).value_or(0); };
  return ScanRange{.start_hz = value(RangeColumn::start),
                   .stop_hz = value(RangeColumn::stop),
                   .step_hz = value(RangeColumn::step),
                   .rbw_hz = value(RangeColumn::rbw),
                   .time_s = value(RangeColumn::time),
                   .attenuation = is_on(text(RangeColumn::attenuation_auto)) ? "auto" : text_of(value(RangeColumn::attenuation)),
                   .preamp = switch_id(is_on(text(RangeColumn::preamp_auto)), is_on(text(RangeColumn::preamp))),
                   .input = text(RangeColumn::input).ends_with('2') ? "2" : "1"};
}

/** Without ranges the scan follows the settings of the receiver. */
Result<ScanRange> EsrDevice::range_of_receiver() {
  auto const window = ask("FREQ:STAR?;:FREQ:STOP?");
  if(!window.has_value()) {
    return std::unexpected(window.error());
  }
  auto const ends = split(*window, ';');
  if(ends.size() != 2) {
    return fail(Code::device_error, std::format("it answers '{}' to FREQ:STAR? and FREQ:STOP?", *window), "scan.ranges");
  }
  auto const flag = [this](std::string_view id) { return held.contains(id) && same_value(held.find(id)->second, Value{true}); };
  double const width = held_number("receiver.rbw", 0);
  return ScanRange{.start_hz = parse_number(ends.front()).value_or(0),
                   .stop_hz = parse_number(ends.back()).value_or(0),
                   .step_hz = width / 3, // about what the instrument takes from the bandwidth
                   .rbw_hz = width,
                   .time_s = held_number("receiver.time", 0),
                   .attenuation = flag("receiver.attenuation.auto") ? "auto" : text_of(held_number("receiver.attenuation", 0)),
                   .preamp = switch_id(flag("receiver.preamp.auto"), flag("receiver.preamp")),
                   .input = held_text("receiver.input") == "2" ? "2" : "1"};
}

Result<void> EsrDevice::read_ranges() {
  auto const count_reply = ask("SCAN:RANG:COUN?");
  if(!count_reply.has_value()) {
    return std::unexpected(count_reply.error());
  }
  auto const count = parse_number(*count_reply);
  if(!count.has_value() || *count < 0 || *count > static_cast<double>(max_ranges)) {
    return fail(Code::device_error, std::format("it answers '{}' to SCAN:RANG:COUN?", *count_reply), "scan.ranges");
  }
  ranges_in_use = *count >= 1;
  // only with a range: the instrument may refuse to be asked about none
  if(auto const probed = ranges_in_use && range_columns.empty() ? probe_range_columns() : Result<void>{}; !probed.has_value()) {
    return probed;
  }
  std::vector<ScanRange> found;
  for(auto const number : iota(1, std::max(1, static_cast<int>(*count)) + 1)) {
    auto range = ranges_in_use ? read_range(number) : range_of_receiver();
    if(!range.has_value()) {
      return std::unexpected(range.error());
    }
    found.push_back(*std::move(range));
  }
  ranges = std::move(found);
  return {};
}

/** The instrument refuses to list what it did not search or measure yet. */
Result<std::vector<Peak>> EsrDevice::read_list(std::string_view name, std::size_t trace) {
  auto const numbers = ask_list(std::format("TRAC? {}{}", name, trace));
  if(!numbers.has_value()) {
    return numbers.error().code == Code::device_error ? Result<std::vector<Peak>>{} : std::unexpected(numbers.error());
  }
  std::vector<Peak> list;
  for(auto const &entry : *numbers | std::views::chunk(columns_per_peak)) {
    if(std::ranges::ssize(entry) == columns_per_peak) {
      list.push_back({.frequency_hz = entry[0], .trace = static_cast<std::int64_t>(trace), .level = entry[1], .detector = {}});
    }
  }
  return list;
}

Result<void> EsrDevice::read_lists() {
  std::vector<Peak> found_peaks;
  std::vector<Peak> found_finals;
  for(auto const trace : shown_traces()) {
    auto const searched = read_list("PLIST", trace);
    auto measured = searched.has_value() ? read_list("FINAL", trace) : searched;
    if(!measured.has_value()) {
      return std::unexpected(measured.error());
    }
    for(auto &peak : *measured) {
      peak.detector = held_text(std::format("final[{}].detector", trace));
    }
    found_peaks.append_range(*searched);
    found_finals.append_range(*measured);
  }
  std::ranges::stable_sort(found_peaks, {}, &Peak::frequency_hz);
  std::ranges::stable_sort(found_finals, {}, &Peak::frequency_hz);
  peaks = std::move(found_peaks);
  finals = std::move(found_finals);
  return {};
}

} // namespace rfbench::plugins::esr
