#include "siglent_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>

#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

Result<Values> SiglentDevice::read(std::span<Id const> ids, Progress &progress) {
  ProgressScope const running{current, progress};
  if(!pending.has_value()) { // a running sweep lets nothing through; its settings are those held
    if(auto const done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
      return std::unexpected(done.error());
    }
    news_due = true;
  }
  return pick(values(), ids);
}

/** A setting another one needs goes before it; the mode may change in the same write. */
int SiglentDevice::rank_of(Parameter const *parameter, Id const &id, Value const &value) const {
  int rank = write_rank(parameter, id, value);
  if(rank >= value_rank && rank < output_on_rank) {
    for(auto const &[name, table] : tables) {
      rank = std::max(rank, value_rank + when_depth(table, id));
    }
  }
  return rank;
}

Result<WriteReport> SiglentDevice::write(Values const &changes, Progress &progress) {
  ProgressScope const running{current, progress};
  auto const parameters = schema().parameters;
  auto const order = write_order(parameters, changes,
                                 [this](Parameter const *parameter, Id const &id, Value const &value) { return rank_of(parameter, id, value); });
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
  auto news = take_news();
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
  if(setting->words.has_value() && same_value(held.at(id), value)) {
    return std::nullopt; // a trace that is on keeps its mode
  }
  std::string const argument = argument_of(*setting, value);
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
  RFBENCH_ASSERT(!pending.has_value()); // a running sweep lets nothing through
  progress.busy_until(std::chrono::steady_clock::now() + options.settle_limit, note);
  auto const sent = scpi.write(command);
  auto const settled = sent.has_value() ? settle(options.settle_limit) : std::unexpected(to_device_error(sent.error()));
  auto const checked = settled.has_value() ? unsettle_on_timeout(scpi.check_errors()) : transport::Result<void>{};
  progress.not_busy();
  if(!settled.has_value()) {
    return std::unexpected(settled.error());
  }
  return checked.has_value() ? Result<void>{} : std::unexpected(to_device_error(checked.error()));
}

Result<void> SiglentDevice::switch_mode(std::string_view target, Progress &progress) {
  if(target == mode) {
    return {};
  }
  release();
  armed = false;
  return lengthy(target == network_mode ? "INST VNA" : "INST SA", progress, "mode").and_then([this] { return read_mode(); }).and_then([this] {
    return refresh();
  });
}

Result<Values> SiglentDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  ProgressScope const running{current, progress};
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
    if(done.has_value()) { // the schema is read before the next look
      done = read_mode().and_then([this] { return refresh(); });
    }
  }
  look_due = true;
  return done.transform([] { return Values{}; });
}

} // namespace rfbench::plugins::siglent
