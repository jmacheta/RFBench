// The result trace of a run, from the traces of its windows.

#include <algorithm>
#include <cmath>
#include <limits>

#include "measure_internal.hpp"
#include "rfbench/measure/run.hpp"

namespace rfbench::measure {

void append(Trace &into, Trace const &more) {
  into.x.insert(into.x.end(), more.x.begin(), more.x.end());
  into.level.insert(into.level.end(), more.level.begin(), more.level.end());
}

double spacing(Trace const &trace) { return trace.x.size() > 1 ? (trace.x.back() - trace.x.front()) / static_cast<double>(trace.x.size() - 1) : 0; }

bool reaches(Trace const &trace, Interval part) {
  double const slack = spacing(trace);
  return !trace.x.empty() && !(trace.x.front() - part.from > slack) && !(part.to - trace.x.back() > slack);
}

Trace clip(Trace const &trace, Interval part, bool last) {
  constexpr double point_slack = 1e-3; // of the spacing: what a point may miss an edge of a part by
  double const slack = point_slack * spacing(trace);
  Trace out;
  for(std::size_t point = 0; point < trace.x.size(); ++point) {
    double const at_x = trace.x[point];
    if(at_x >= part.from - slack && (at_x < part.to - slack || (last && at_x <= part.to + slack))) {
      out.x.push_back(at_x);
      out.level.push_back(trace.level[point]);
    }
  }
  return out;
}

std::optional<RunSweep> read_sweep(device::Frame const &frame, device::Schema const &schema) {
  auto const *const values = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels.front().data);
  auto const unit = frame.channels.empty() ? std::nullopt : LevelUnit::of(frame.channels.front().unit);
  if(values == nullptr || !unit) {
    return std::nullopt;
  }
  RunSweep out{.trace = {.x = x_values(frame.x, values->size()), .level = {}}};
  out.trace.level.reserve(values->size());
  for(float const value : *values) {
    out.trace.level.push_back(unit->dbm(static_cast<double>(value)));
  }
  auto const rbw = number_of(frame, schema, "spectrum.rbw");
  out.rbw_assumed = !rbw && out.trace.x.size() > 1;
  out.rbw = rbw.value_or(out.trace.x.size() > 1 ? out.trace.x[1] - out.trace.x[0] : 1);
  out.noise_bandwidth = out.rbw * number_of(frame, schema, "spectrum.enbw_ratio").value_or(1);
  return out;
}

Joined Joined::with(Trace const &own, Judged const &judged) const {
  Joined out = *this;
  append(out.trace, own);
  if(auto const found = worst_of(judged); found && (!out.worst || found->margin <= out.worst->margin)) {
    out.worst = found;
  }
  take_smallest(out.margins, judged.margins);
  return out;
}

namespace {

constexpr double gap_spacings = 1.5; // farther apart than that is a gap

/** Every `factor` points as their maximum, at the x of that point. */
void add_part(Trace &out, Trace const &trace, std::size_t first, std::size_t past, std::size_t factor) RFBENCH_PRE(factor > 0 && first < past) {
  for(std::size_t from = first; from < past; from += factor) {
    std::size_t best = from;
    for(std::size_t point = from + 1; point < std::min(from + factor, past); ++point) {
      if(std::isnan(trace.level[best]) || trace.level[point] > trace.level[best]) {
        best = point;
      }
    }
    out.x.push_back(trace.x[best]);
    out.level.push_back(trace.level[best]);
  }
}

// The points [first, past) of a trace, and how far apart they are.
struct Part {
  Trace const *trace;
  std::size_t first;
  std::size_t past;
  double spacing;
};

} // namespace

Trace result_trace(std::vector<Trace const *> const &traces) {
  std::vector<Part> parts;
  std::vector<Interval> covered;
  for(Trace const *const trace : traces) {
    std::size_t const count = trace->x.size();
    if(count == 0) {
      continue;
    }
    double const spacing = count > 1 ? (trace->x.back() - trace->x.front()) / static_cast<double>(count - 1) : 0;
    auto const is_covered = [&](double at_x) { return std::ranges::any_of(covered, [at_x](Interval const &one) { return one.contains(at_x); }); };
    std::size_t first = 0;
    for(std::size_t point = 0; point <= count; ++point) {
      if(point == count || is_covered(trace->x[point])) {
        if(point > first) {
          parts.push_back({.trace = trace, .first = first, .past = point, .spacing = spacing});
        }
        first = point + 1;
      }
    }
    covered.push_back({.from = trace->x.front(), .to = trace->x.back()});
  }
  std::ranges::sort(parts, {}, [](Part const &part) { return part.trace->x[part.first]; });
  std::size_t total = 0;
  for(Part const &part : parts) {
    total += part.past - part.first;
  }
  // Room for the gap between two parts and for what each part rounds up.
  std::size_t const room = max_result_points - std::min(max_result_points / 2, 2 * parts.size());
  std::size_t const factor = std::max<std::size_t>(1, (total + room - 1) / room);
  Trace out;
  double spacing = 0;
  for(Part const &part : parts) {
    double const start = part.trace->x[part.first];
    if(!out.x.empty() && start - out.x.back() > gap_spacings * std::max(spacing, part.spacing) * static_cast<double>(factor)) {
      out.x.push_back((out.x.back() + start) / 2);
      out.level.push_back(std::numeric_limits<double>::quiet_NaN());
    }
    add_part(out, *part.trace, part.first, part.past, factor);
    spacing = part.spacing;
  }
  return out;
}

} // namespace rfbench::measure
