#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/levels.hpp"
#include "rfbench/measure/monitor.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// "in the same place" and "one signal": this many RBW, or points without one
constexpr double same_place = 3;
// a pause longer than both is a gap
constexpr double gap_s = 10;
constexpr double gap_intervals = 4;

double seconds(MonitorTime since, MonitorTime until) { return std::chrono::duration<double>(until - since).count(); }

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a level and a distance
std::vector<MonitorGroup> groups_of(MonitorSweep const &sweep, double hysteresis, double near) {
  std::vector<MonitorGroup> out;
  for(std::size_t point = 0; point < sweep.x.size(); ++point) {
    if(!(sweep.margin[point] < hysteresis)) { // NaN too
      continue;
    }
    if(out.empty() || sweep.x[point] - out.back().high > near) {
      out.push_back({.low = sweep.x[point], .high = sweep.x[point], .worst = point});
      continue;
    }
    out.back().high = sweep.x[point];
    if(sweep.margin[point] < sweep.margin[out.back().worst]) {
      out.back().worst = point;
    }
  }
  return out;
}

/** Whether no point from `low` to `high` is judged, so nothing says a signal there has gone. */
bool blind(MonitorSweep const &sweep, double low, double high) {
  for(std::size_t point = 0; point < sweep.x.size(); ++point) {
    if(sweep.x[point] >= low && sweep.x[point] <= high && !std::isnan(sweep.margin[point])) {
      return false;
    }
  }
  return true;
}

void take(MonitorEvent &event, MonitorSweep const &sweep, std::size_t point) {
  event.x = sweep.x[point];
  event.level = sweep.level[point];
  event.limit = sweep.limit[point];
  event.margin = sweep.margin[point];
}

/** The margin in dB and the limit of one line at one point; nullopt where the line does not judge. */
struct Point {
  double limit = 0;
  double margin = 0;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a frequency and a level
std::optional<Point> judge_point(LimitSpec const &line, double at_x, double level, std::pair<double, double> shift, LevelUnit const *unit) {
  auto const on_line = line_level(line, at_x - shift.first);
  if(!on_line) {
    return std::nullopt;
  }
  double const limit = *on_line + shift.second;
  double const above = unit != nullptr ? unit->dbm(level) - unit->dbm(limit) : level - limit;
  return Point{.limit = limit, .margin = line.kind == LimitKind::upper ? -above : above};
}

/** Why a line cannot judge a channel in `unit`, "" when it can. */
std::string refusal(LimitSpec const &line, std::string const &unit) {
  if(line.format != SFormat::logmag) {
    return "the format needs a complex channel";
  }
  if(line.relative) {
    return unit.starts_with("dB") ? std::string{} : "a relative line needs a dB-scale channel";
  }
  return line.unit == unit ? std::string{} : "the line's unit is not the trace's unit";
}

/** Takes into `out` the points where `line` is worse than what is there; why it cannot judge, "" when it can. */
std::string judge_line(LimitSpec const &line, device::Frame const &frame, device::Schema const &schema, MonitorSweep &out) {
  auto const channel = line.channel.empty() ? frame.channels.begin() : std::ranges::find(frame.channels, line.channel, &device::Channel::id);
  auto const *const values = channel == frame.channels.end() ? nullptr : std::get_if<std::vector<float>>(&channel->data);
  if(values == nullptr || values->size() != out.x.size()) {
    return "the line's trace delivers no channel";
  }
  if(auto why = refusal(line, channel->unit); !why.empty()) {
    return why;
  }
  std::pair<double, double> shift{0, 0};
  if(line.relative) {
    std::string why;
    auto const shifts = reference_shifts(line, frame, schema, {}, channel->id, why);
    if(!shifts) {
      return why;
    }
    shift = *shifts;
  }
  auto const unit = LevelUnit::of(channel->unit);
  LevelUnit const *const scale = unit ? &*unit : nullptr;
  for(std::size_t point = 0; point < out.x.size(); ++point) {
    auto const value = static_cast<double>((*values)[point]);
    auto const judged = judge_point(line, out.x[point], value, shift, scale);
    if(judged && !std::isnan(judged->margin) && !(out.margin[point] <= judged->margin)) {
      out.level[point] = value;
      out.limit[point] = judged->limit;
      out.margin[point] = judged->margin;
    }
  }
  return {};
}

std::optional<double> worse(std::optional<double> one, std::optional<double> other) {
  if(one && other) {
    return std::min(*one, *other);
  }
  return one ? one : other;
}

} // namespace

MonitorSweep judge_sweep(device::Frame const &frame, device::Schema const &schema, std::vector<LimitSpec> const &lines,
                         std::optional<double> threshold) {
  MonitorSweep out{.time = frame.time, .x = {}, .level = {}, .limit = {}, .margin = {}, .unit = {}, .problem = {}};
  auto const *const first = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels.front().data);
  if(first == nullptr || frame.x.unit != "Hz" || frame.y.has_value()) {
    out.problem = "the sweep is no spectrum";
    return out;
  }
  out.unit = frame.channels.front().unit;
  out.rbw = number_of(frame, schema, "spectrum.rbw").value_or(0);
  out.x = x_values(frame.x, first->size());
  auto const nan = std::numeric_limits<double>::quiet_NaN();
  out.level.assign(first->begin(), first->end());
  out.limit.assign(out.x.size(), nan);
  out.margin.assign(out.x.size(), nan);
  // Margins are in dB: of powers and voltages through dBm, of any other dB scale as they are.
  auto const unit = LevelUnit::of(out.unit);
  if(!unit && !out.unit.starts_with("dB")) {
    out.problem = "the trace's unit " + out.unit + " is no level";
    return out;
  }
  LevelUnit const *const scale = unit ? &*unit : nullptr;
  if(lines.empty()) {
    for(std::size_t point = 0; threshold && point < out.x.size(); ++point) {
      out.limit[point] = *threshold;
      out.margin[point] = scale != nullptr ? scale->dbm(*threshold) - scale->dbm(out.level[point]) : *threshold - out.level[point];
    }
    return out;
  }
  std::string named;
  std::string last;
  bool judged = false;
  for(LimitSpec const &line : lines) {
    auto why = judge_line(line, frame, schema, out);
    judged = judged || why.empty();
    if(!why.empty()) {
      if(named.empty()) {
        named.append("line ").append(line.name.empty() ? line.id : line.name).append(": ").append(why);
      }
      last = std::move(why);
    }
  }
  out.problem = judged ? named : last;
  return out;
}

void MonitorTimeline::add(MonitorTime time, std::optional<double> margin) {
  if(margins.empty()) {
    start = time;
  }
  auto const place = [&] { return static_cast<std::size_t>(std::max(0.0, seconds(start, time) / bin_s)); };
  while(place() >= capacity) {
    bin_s *= 2;
    for(std::size_t index = 0; 2 * index < margins.size(); ++index) {
      std::size_t const second = (2 * index) + 1;
      margins[index] = second < margins.size() ? worse(margins[2 * index], margins[second]) : margins[2 * index];
    }
    margins.resize((margins.size() + 1) / 2);
  }
  std::size_t const index = place();
  if(index >= margins.size()) {
    margins.resize(index + 1);
  }
  margins[index] = worse(margins[index], margin);
}

void Monitor::keep(MonitorEvent event, std::vector<MonitorEvent> &out) {
  out.push_back(event);
  finished.push_back(std::move(event));
}

void Monitor::trim() {
  while(!finished.empty() && size() > event_capacity) {
    finished.pop_front();
    ++dropped_count;
  }
}

std::vector<MonitorEvent> Monitor::end(MonitorTime time, std::string const &note) {
  std::vector<MonitorEvent> out;
  for(Open &one : open) {
    one.event.end = one.seen;
    keep(std::move(one.event), out);
  }
  open.clear();
  if(!note.empty()) {
    keep({.id = ++next_id, .start = time, .end = time, .note = note}, out);
  }
  trim();
  return out;
}

std::vector<MonitorEvent> Monitor::break_off(MonitorSweep const &sweep) {
  std::vector<MonitorEvent> out;
  if(last_time) {
    MonitorTime const since = *last_time;
    double const interval = seconds(since, sweep.time);
    if(interval > std::max({gap_s, hold, gap_intervals * last_interval})) {
      out = end(sweep.time, "gap");
      finished.back().start = since;
      out.back().start = since;
    } else {
      last_interval = interval;
      if(sweep.x.size() != points || sweep.x.front() != first_x || sweep.x.back() != last_x || sweep.unit != unit) {
        out = end(sweep.time, "settings changed");
      }
    }
  }
  last_time = sweep.time;
  points = sweep.x.size();
  first_x = sweep.x.front();
  last_x = sweep.x.back();
  unit = sweep.unit;
  return out;
}

void Monitor::follow(Open &one, MonitorSweep const &sweep, std::vector<MonitorGroup> const &groups, std::vector<bool> &claimed, double near) {
  bool seen = false;
  bool over = false;
  std::optional<std::pair<double, double>> extent;
  for(std::size_t index = 0; index < groups.size(); ++index) {
    MonitorGroup const &group = groups[index];
    if(group.low > one.high + near || group.high < one.low - near) {
      continue;
    }
    seen = true;
    if(claimed[index]) {
      continue;
    }
    claimed[index] = true;
    extent = {extent ? std::min(extent->first, group.low) : group.low, extent ? std::max(extent->second, group.high) : group.high};
    over = over || sweep.margin[group.worst] < 0;
    if(sweep.margin[group.worst] < one.event.margin) {
      take(one.event, sweep, group.worst);
    }
  }
  if(extent) {
    std::tie(one.low, one.high) = *extent;
  }
  one.event.count += over ? 1U : 0U;
  if(seen || blind(sweep, one.low, one.high)) {
    one.seen = sweep.time;
  }
}

std::vector<MonitorEvent> Monitor::add(MonitorSweep const &sweep) {
  if(sweep.x.size() < 2) {
    return {};
  }
  std::vector<MonitorEvent> out = break_off(sweep);

  std::optional<double> worst;
  for(double const margin : sweep.margin) {
    if(!std::isnan(margin)) {
      worst = worse(worst, margin);
    }
  }
  bins.add(sweep.time, worst);

  double const spacing = std::abs(last_x - first_x) / static_cast<double>(points - 1);
  double const near = same_place * (sweep.rbw > 0 ? sweep.rbw : spacing);
  std::vector<MonitorGroup> const groups = groups_of(sweep, hysteresis, near);
  std::vector<bool> claimed(groups.size(), false);
  for(Open &one : open) {
    follow(one, sweep, groups, claimed, near);
  }
  std::erase_if(open, [&](Open &one) {
    if(one.seen == sweep.time || seconds(one.seen, sweep.time) < hold) {
      return false;
    }
    one.event.end = one.seen;
    keep(std::move(one.event), out);
    return true;
  });
  for(std::size_t index = 0; index < groups.size() && open.size() < open_capacity; ++index) {
    MonitorGroup const &group = groups[index];
    if(claimed[index] || !(sweep.margin[group.worst] < 0)) {
      continue;
    }
    Open one{
        .event = {.id = ++next_id, .start = sweep.time, .end = {}, .note = {}, .count = 1}, .low = group.low, .high = group.high, .seen = sweep.time};
    take(one.event, sweep, group.worst);
    open.push_back(std::move(one));
  }
  trim();
  return out;
}

std::vector<MonitorEvent> Monitor::events() const {
  std::vector<MonitorEvent> out{finished.begin(), finished.end()};
  std::ranges::transform(open, std::back_inserter(out), &Open::event);
  std::ranges::sort(out, {}, &MonitorEvent::id);
  return out;
}

} // namespace rfbench::measure
