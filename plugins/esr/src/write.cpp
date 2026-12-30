#include "esr_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <thread>
#include <tuple>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr std::size_t max_peaks = 500;

/** The mode decides what the others are, unit and range what a level means, and an automatic goes off with a value written after it. */
int write_rank(Parameter const *parameter, Id const &id) {
  if(id == "mode") {
    return 0;
  }
  if(id == "unit.power" || id == "display.range" || (parameter != nullptr && !parameter->auto_of.empty())) {
    return 1;
  }
  return 2;
}

bool nearly(double left, double right) {
  constexpr double relative = 1e-6; // a reply can have seven digits
  return std::abs(left - right) <= relative * std::max(std::abs(left), std::abs(right));
}

bool took(Value const &wanted, Value const &now) {
  auto const left = as_number(wanted);
  auto const right = as_number(now);
  return left.has_value() && right.has_value() ? nearly(*left, *right) : same_value(wanted, now);
}

std::optional<std::size_t> column_of(Table const &table, std::string_view name) {
  auto const place = static_cast<std::size_t>(std::ranges::find(table.columns, name) - table.columns.begin());
  return place < table.columns.size() ? std::optional{place} : std::nullopt;
}

std::vector<std::size_t> write_order(std::vector<Parameter> const &parameters, Values const &changes) {
  std::vector<std::size_t> order = iota(std::size_t{0}, changes.size()) | std::ranges::to<std::vector>();
  std::ranges::stable_sort(order, {}, [&](std::size_t index) {
    Id const &id = changes[index].first;
    return write_rank(find_parameter(parameters, id), id);
  });
  return order;
}

/** What the write became: the value held now, and applied or coerced. */
void judge(WriteResult &result, Value const &wanted, Values const &now) {
  Value const *const held_value = find_value(now, result.id);
  result.value = held_value == nullptr ? Value{} : *held_value;
  if(result.outcome != Outcome::rejected) {
    result.outcome = took(wanted, result.value) ? Outcome::applied : Outcome::coerced;
  }
}

/** The attenuation, preamplifier and input of one range, as far as the receiver has them. */
void add_front_end(std::vector<std::string> &commands, std::string_view name, ScanRange const &range, ScanLimits const &limits) {
  auto const add = [&](std::string_view command, std::string_view argument) { commands.push_back(std::format("{}{} {}", name, command, argument)); };
  auto const automatic = [](std::vector<Choice> const &choices) { return std::ranges::contains(choices, std::string{"auto"}, &Choice::id); };
  if(!limits.attenuation.empty()) {
    if(automatic(limits.attenuation)) {
      add("INP:ATT:AUTO", range.attenuation == "auto" ? "ON" : "OFF");
    }
    if(range.attenuation != "auto") {
      add("INP:ATT", range.attenuation);
    }
  }
  if(!limits.preamp.empty()) {
    if(automatic(limits.preamp)) {
      add("INP:GAIN:AUTO", range.preamp == "auto" ? "ON" : "OFF");
    }
    if(range.preamp != "auto") {
      add("INP:GAIN", range.preamp == "on" ? "ON" : "OFF");
    }
  }
  if(!limits.input.empty()) {
    add("INP:TYPE", "INPUT" + range.input);
  }
}

std::vector<std::string> range_commands(std::vector<ScanRange> const &wanted, ScanLimits const &limits) {
  std::vector<std::string> commands = {std::format("SCAN:RANG:COUN {}", wanted.size())};
  for(auto const &[index, range] : enumerate(wanted)) {
    std::string const name = std::format("SCAN{}:", index + 1);
    auto const add = [&](std::string_view command, std::string_view argument) {
      commands.push_back(std::format("{}{} {}", name, command, argument));
    };
    add("STAR", text_of(range.start_hz));
    add("STOP", text_of(range.stop_hz));
    add("STEP", text_of(range.step_hz));
    add("BAND:RES", text_of(range.rbw_hz));
    add("TIME", text_of(range.time_s));
    add_front_end(commands, name, range, limits);
  }
  return commands;
}

} // namespace

Result<Values> EsrDevice::read(std::span<Id const> ids, Progress &progress) {
  Current const running{*this, progress};
  lists_due = lists_due || ids.empty() || std::ranges::any_of(ids, [](Id const &id) { return id == "scan.peaks" || id == "scan.final"; });
  if(auto const done = reread(); !done.has_value()) {
    return std::unexpected(done.error());
  }
  look_due = true;
  return pick(values(), ids);
}

Result<WriteReport> EsrDevice::write(Values const &changes, Progress &progress) {
  Current const running{*this, progress};
  auto const parameters = schema().parameters;
  auto const order = write_order(parameters, changes);
  WriteReport report;
  report.results.resize(changes.size());
  bool sent = false;
  for(auto const index : order) {
    auto const &[id, value] = changes[index];
    auto &result = report.results[index];
    result.id = id;
    if(id == "continuous" && std::holds_alternative<bool>(value)) {
      continuous = std::get<bool>(value);
      continue;
    }
    auto const now = schema().parameters;
    auto reason = check_change(now, id, value);
    if(!reason.has_value()) {
      sent = true;
      lists_due = lists_due || id == "unit.power"; // their levels are in the old unit
      // without ranges the scan follows the receiver
      if(pending.has_value() && (find_parameter(now, id)->shapes_data || (receiving() && !ranges_in_use && id.starts_with("receiver.")))) {
        abort_measurement();
      }
      auto const done = id == "mode"
                            ? switch_mode(std::get<std::string>(value), progress).transform_error([](Error const &error) { return error.message; })
                            : apply(id, value);
      if(!done.has_value()) {
        reason = done.error();
      }
    }
    if(reason.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = *std::move(reason);
    }
  }
  if(sent) {
    readings_refused = false;
    if(auto const done = refresh(); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  Values const now = values();
  for(auto const &[index, result] : enumerate(report.results)) {
    judge(result, changes[static_cast<std::size_t>(index)].second, now);
  }
  News news = take_news();
  report.changed = std::move(news.values);
  report.schema_changed = news.schema;
  report.settings_sequence = sequence;
  return report;
}

/** Why the instrument did not take it. */
std::expected<void, std::string> EsrDevice::apply(Id const &id, Value const &value) {
  for(auto const index : iota(std::size_t{0}, max_levels)) {
    if(id == std::format("level[{}].detector", index + 1)) {
      return write_level(index, std::get<std::string>(value));
    }
  }
  if(id == "scan.ranges") {
    return write_ranges(std::get<Table>(value));
  }
  if(id == "scan.peaks") {
    return write_peaks(std::get<Table>(value));
  }
  auto const &table = tables.at(mode);
  auto const setting = std::ranges::find_if(table, [&](Setting const &one) { return one.id == id && one.answers == true && in_force(one); });
  if(setting == table.end()) {
    return std::unexpected{"read-only"};
  }
  Value const wanted = setting->from_bottom ? Value{as_number(value).value_or(0) - grid_height(*setting)} : value;
  auto const sent = send(std::format("{} {}", setting->command, argument_of(*setting, wanted)));
  if(!sent.has_value()) {
    return std::unexpected{sent.error().message};
  }
  held.insert_or_assign(id, wanted); // later entries are computed from it
  if(!setting->tokens.empty() || setting->type == Type::boolean) {
    bool const brings_new = std::ranges::any_of(
        table, [&](Setting const &one) { return one.when.has_value() && one.when->id == id && !one.answers.has_value() && in_force(one); });
    if(auto const done = brings_new ? read_settings(true) : Result<void>{}; !done.has_value()) {
      return std::unexpected{done.error().message};
    }
  }
  return {};
}

std::expected<void, std::string> EsrDevice::write_level(std::size_t index, std::string const &detector) {
  auto wanted = levels;
  if(detector != "off" && std::ranges::contains(wanted, detector) && wanted.at(index) != detector) {
    return std::unexpected{"another reading has this detector"};
  }
  wanted.at(index) = detector;
  std::string list;
  for(auto const &one : wanted) {
    if(one != "off") {
      list += std::format("{}{}", list.empty() ? "" : ",", scpi_of(receiver_detectors(), one));
    }
  }
  if(auto const sent = send("DET:REC " + list); !sent.has_value()) {
    return std::unexpected{sent.error().message};
  }
  levels = std::move(wanted);
  return {};
}

std::expected<void, std::string> EsrDevice::write_ranges(Table const &table) {
  auto const limits = scan_limits();
  auto const wanted = scan_ranges_from(table, limits);
  if(!wanted.has_value()) {
    return std::unexpected{wanted.error()};
  }
  auto const commands = range_commands(*wanted, limits);
  for(auto const &command : commands) {
    if(auto const sent = send(command); !sent.has_value()) {
      return std::unexpected{sent.error().message};
    }
  }
  return {};
}

/** The instrument puts each frequency on its traces and reads their levels itself. */
std::expected<void, std::string> EsrDevice::write_peaks(Table const &table) {
  auto const column = column_of(table, "frequency");
  if(!column.has_value() || table.rows.size() > max_peaks) {
    return std::unexpected{std::format("a peak list has a frequency column and up to {} rows", max_peaks)};
  }
  std::vector<double> wanted;
  for(auto const &row : table.rows) {
    auto const frequency = *column < row.size() ? std::visit([](auto const &cell) { return as_number(Value{cell}); }, row[*column]) : std::nullopt;
    if(!frequency.has_value() || !std::isfinite(*frequency)) {
      return std::unexpected{"a peak needs a frequency"};
    }
    if(!std::ranges::contains(wanted, *frequency)) {
      wanted.push_back(*frequency);
    }
  }
  auto sent = send("CALC:PSE:CLE");
  for(auto const frequency : wanted) {
    if(sent.has_value()) {
      sent = send("CALC:PSE:ADD " + text_of(frequency));
    }
  }
  auto const listed = read_lists(); // also after a refused frequency
  if(!sent.has_value()) {
    return std::unexpected{sent.error().message};
  }
  return listed.transform_error([](Error const &error) { return error.message; });
}

Result<void> EsrDevice::switch_mode(std::string_view target, Progress &progress) {
  release();
  armed = false;
  progress.busy_until(std::chrono::steady_clock::now() + options.mode_switch_limit, "mode");
  auto const sent = scpi.write(target == receiver_mode ? "INST REC" : "INST SAN");
  auto done = sent.has_value() ? wait_ready(options.mode_switch_limit) : std::unexpected(to_device_error(sent.error()));
  progress.not_busy();
  return done.and_then([this] { return read_mode(); }).and_then([this] { return refresh(); });
}

Result<Values> EsrDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  Current const running{*this, progress};
  if(action == "single_sweep") {
    abort_measurement();
    armed = true;
    return Values{};
  }
  if(action == "preset") {
    return preset(progress);
  }
  if(receiving() && action == "peak_search") {
    auto const done = send("CALC:PSE").and_then([this] { return wait_ready(options.mode_switch_limit); }).and_then([this] { return read_lists(); });
    look_due = true;
    return done.transform([] { return Values{}; });
  }
  if(receiving() && action == "final_measurement") {
    return measure_peaks(progress);
  }
  return fail(Code::invalid_argument, "no such action", action);
}

Result<Values> EsrDevice::preset(Progress &progress) {
  abort_measurement();
  armed = false;
  progress.busy_until(std::chrono::steady_clock::now() + options.mode_switch_limit, "preset");
  auto const sent = scpi.write("*RST");
  auto done = sent.has_value() ? wait_ready(options.mode_switch_limit) : std::unexpected(to_device_error(sent.error()));
  progress.not_busy();
  taken = false;
  peaks.clear();
  finals.clear();
  look_due = true;
  return done.transform([] { return Values{}; });
}

Result<Values> EsrDevice::measure_peaks(Progress &progress) {
  if(peaks.empty()) {
    return fail(Code::invalid_argument, "the peak list is empty", "final_measurement");
  }
  abort_measurement();
  if(auto const sent = send("FME:AUTO ON"); !sent.has_value()) { // else it waits for a key at every peak
    return std::unexpected(sent.error());
  }
  if(auto const sent = scpi.write("*CLS;:INIT2:FME;*OPC"); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  auto const start = std::chrono::steady_clock::now();
  double const expected_s = held_number("final.time", 1) * static_cast<double>(peaks.size());
  for(;;) {
    if(auto const stop = progress.stop_requested(); stop == StopReason::cancel || stop == StopReason::close) {
      std::ignore = scpi.write("ABOR");
      return fail(Code::cancelled, "the final measurement was cancelled", "final_measurement");
    }
    auto const ended = measurement_ended();
    if(!ended.has_value()) {
      std::ignore = scpi.write("ABOR"); // a cancel may end the query itself
      return std::unexpected(ended.error());
    }
    if(*ended) {
      break;
    }
    constexpr double almost = 0.99;
    double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    progress.report(std::min(almost, elapsed_s / std::max(expected_s, 1e-3)), "final measurement");
    std::this_thread::sleep_for(options.poll_interval);
  }
  look_due = true;
  return read_lists().transform([] { return Values{}; });
}

} // namespace rfbench::plugins::esr
