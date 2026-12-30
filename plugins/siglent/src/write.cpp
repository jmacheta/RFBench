#include "siglent_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

/** The mode decides what the others are, the unit what a level means, and an automatic goes off with a value written after it. */
int write_rank(Parameter const *parameter, Id const &id) {
  if(id == "mode") {
    return 0;
  }
  if(id == "unit.power" || (parameter != nullptr && !parameter->auto_of.empty())) {
    return 1;
  }
  return 2;
}

bool took(Value const &wanted, Value const &now) {
  constexpr double relative = 1e-6;
  auto const left = as_number(wanted);
  auto const right = as_number(now);
  return left.has_value() && right.has_value() ? std::abs(*left - *right) <= relative * std::max(std::abs(*left), std::abs(*right))
                                               : same_value(wanted, now);
}

} // namespace

Result<Values> SiglentDevice::read(std::span<Id const> ids, Progress &progress) {
  Current const running{*this, progress};
  if(!pending.has_value()) { // a running sweep lets nothing through; its settings are those held
    if(auto const done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
      return std::unexpected(done.error());
    }
    look_due = true;
  }
  Values all = values();
  if(ids.empty()) {
    return all;
  }
  Values wanted;
  for(auto const &id : ids) {
    Value const *const value = find_value(all, id);
    if(value == nullptr) {
      return fail(Code::invalid_argument, "not a parameter of the current mode", id);
    }
    wanted.emplace_back(id, *value);
  }
  return wanted;
}

Result<WriteReport> SiglentDevice::write(Values const &changes, Progress &progress) {
  Current const running{*this, progress};
  auto const parameters = schema().parameters;
  std::vector<std::size_t> order = iota(std::size_t{0}, changes.size()) | std::ranges::to<std::vector>();
  std::ranges::stable_sort(order, {}, [&](std::size_t index) {
    Id const &id = changes[index].first;
    return write_rank(find_parameter(parameters, id), id);
  });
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
    auto reason = check_change(schema().parameters, id, value);
    if(!reason.has_value()) {
      sent = true;
      abort_sweep();
      if(id == "mode") {
        auto const switched = switch_mode(std::get<std::string>(value), progress);
        reason = switched.has_value() ? std::nullopt : std::optional{switched.error().message};
      } else {
        reason = apply(id, value);
      }
    }
    if(reason.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = *std::move(reason);
    }
  }
  if(sent) {
    if(auto const done = refresh(); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  Values const now = values();
  for(auto const &[index, result] : enumerate(report.results)) {
    Value const *const held_value = find_value(now, result.id);
    result.value = held_value == nullptr ? Value{} : *held_value;
    if(result.outcome != Outcome::rejected) {
      result.outcome = took(changes[static_cast<std::size_t>(index)].second, result.value) ? Outcome::applied : Outcome::coerced;
    }
  }
  News news = take_news();
  report.changed = std::move(news.values);
  report.schema_changed = news.schema;
  report.settings_sequence = sequence;
  return report;
}

/** Why the instrument did not take it. */
std::optional<std::string> SiglentDevice::apply(Id const &id, Value const &value) {
  if(id == "s_parameters.select") {
    selected = std::get<std::string>(value);
    return std::nullopt;
  }
  auto &table = tables.at(mode);
  auto const setting = std::ranges::find_if(table, [&](Setting const &one) { return one.id == id && available(one); });
  if(setting == table.end() || setting->read_only) {
    return "read-only";
  }
  std::string argument = argument_of(*setting, value);
  if(setting->type == Type::boolean && setting->command.ends_with(":MODE")) { // a trace
    if(same_value(held.at(id), value)) {
      return std::nullopt;
    }
    argument = std::get<bool>(value) ? "WRIT" : "BLAN";
  }
  if(auto const sent = send(std::format("{} {}", setting->command, argument)); !sent.has_value()) {
    return sent.error().message;
  }
  if(setting->type == Type::boolean || setting->type == Type::choice) {
    held.insert_or_assign(id, value); // decides which others are in force for the rest of this write
    for(auto &one : table) {
      if(one.when.has_value() && one.when->id == id && !one.answers.has_value() && in_force(one)) {
        if(auto const done = read_setting(one); !done.has_value()) {
          return done.error().message;
        }
      }
    }
  }
  return std::nullopt;
}

/** Sends what the instrument needs a while for. */
Result<void> SiglentDevice::lengthy(std::string_view command, Progress &progress, std::string_view note) {
  progress.busy_until(std::chrono::steady_clock::now() + options.settle_limit, note);
  auto const sent = scpi.write(command);
  auto const settled = sent.has_value() ? settle(options.settle_limit) : std::unexpected(to_device_error(sent.error()));
  auto const checked = settled.has_value() ? scpi.check_errors() : transport::Result<void>{};
  progress.not_busy();
  if(!settled.has_value()) {
    return std::unexpected(settled.error());
  }
  return checked.has_value() ? Result<void>{} : std::unexpected(to_device_error(checked.error()));
}

Result<void> SiglentDevice::switch_mode(std::string_view target, Progress &progress) {
  release();
  armed = false;
  return lengthy(target == network_mode ? "INST VNA" : "INST SA", progress, "mode").and_then([this] { return read_mode(); }).and_then([this] {
    return refresh();
  });
}

Result<Values> SiglentDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  Current const running{*this, progress};
  if(action == "single_sweep") {
    abort_sweep();
    armed = true;
    return Values{};
  }
  bool const presets = action == "preset";
  if(!presets && (action != "auto_tune" || measures_network())) {
    return fail(Code::invalid_argument, "no such action", action);
  }
  abort_sweep();
  auto done = unsettled ? settle(options.settle_limit).transform([](auto const &) {}) : Result<void>{};
  if(done.has_value()) {
    done = lengthy(presets ? "*RST" : "FREQ:TUNE:IMM", progress, presets ? "preset" : "auto tune");
  }
  if(presets) {
    armed = false;
    taken = false;
    put_back.clear();
  }
  look_due = true;
  return done.transform([] { return Values{}; });
}

} // namespace rfbench::plugins::siglent
