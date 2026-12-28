#include "rfbench/device/scan_ranges.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include "rfbench/device/helpers.hpp"

namespace rfbench::device {

using std::views::iota;

namespace {

struct NumberColumn {
  std::string_view id;
  std::string_view label;
  std::string_view unit;
  double ScanRange::*cell;
};

struct ChoiceColumn {
  std::string_view id;
  std::string_view label;
  std::vector<Choice> ScanLimits::*options;
  std::string ScanRange::*cell;
};

constexpr std::array<NumberColumn, 5> number_columns = {{{.id = "start", .label = "Start", .unit = "Hz", .cell = &ScanRange::start_hz},
                                                         {.id = "stop", .label = "Stop", .unit = "Hz", .cell = &ScanRange::stop_hz},
                                                         {.id = "step", .label = "Step", .unit = "Hz", .cell = &ScanRange::step_hz},
                                                         {.id = "rbw", .label = "RBW", .unit = "Hz", .cell = &ScanRange::rbw_hz},
                                                         {.id = "time", .label = "Time", .unit = "s", .cell = &ScanRange::time_s}}};
constexpr std::array<ChoiceColumn, 3> choice_columns = {
    {{.id = "attenuation", .label = "Attenuation", .options = &ScanLimits::attenuation, .cell = &ScanRange::attenuation},
     {.id = "preamp", .label = "Preamp", .options = &ScanLimits::preamp, .cell = &ScanRange::preamp},
     {.id = "input", .label = "Input", .options = &ScanLimits::input, .cell = &ScanRange::input}}};

auto offered(ScanLimits const &limits) {
  return choice_columns | std::views::filter([&limits](ChoiceColumn const &column) { return !(limits.*column.options).empty(); });
}

constexpr double min_step_hz = 1;

double nearest(std::vector<double> const &allowed, double wanted) {
  return *std::ranges::min_element(allowed, {}, [wanted](double value) { return std::abs(std::log(value / wanted)); });
}

std::string row_error(std::size_t row, std::string_view reason) { return std::format("range {}: {}", row + 1, reason); }

std::expected<ScanRange, std::string> range_of(Table const &table, std::size_t row, ScanLimits const &limits) {
  auto const &cells = table.rows[row];
  auto const cell_of = [&](std::string_view id) -> Scalar const * {
    auto const found = static_cast<std::size_t>(std::ranges::find(table.columns, id) - table.columns.begin());
    return found < cells.size() ? &cells[found] : nullptr;
  };
  ScanRange range;
  for(auto const &column : number_columns) {
    Scalar const *const cell = cell_of(column.id);
    auto const number = cell == nullptr ? std::nullopt : std::visit([](auto const &held) { return as_number(Value{held}); }, *cell);
    if(!number.has_value() || !std::isfinite(*number)) {
      return std::unexpected(row_error(row, std::format("a number is required for {}", column.id)));
    }
    range.*column.cell = *number;
  }
  for(auto const &column : offered(limits)) {
    Scalar const *const cell = cell_of(column.id);
    auto const *const text = cell == nullptr ? nullptr : std::get_if<std::string>(cell);
    if(text == nullptr || !std::ranges::contains(limits.*column.options, *text, &Choice::id)) {
      return std::unexpected(row_error(row, std::format("not one of the choices for {}", column.id)));
    }
    range.*column.cell = *text;
  }
  range.start_hz = std::round(std::clamp(range.start_hz, limits.frequency.min, limits.frequency.max));
  range.stop_hz = std::round(std::clamp(range.stop_hz, limits.frequency.min, limits.frequency.max));
  range.time_s = std::clamp(range.time_s, limits.time.min, limits.time.max);
  range.rbw_hz = nearest(limits.rbws, std::max(range.rbw_hz, limits.rbws.front()));
  if(range.start_hz >= range.stop_hz) {
    return std::unexpected(row_error(row, "the stop is not above the start"));
  }
  return range;
}

} // namespace

Parameter scan_ranges_parameter(ScanLimits const &limits) {
  Parameter parameter;
  parameter.id = "scan.ranges";
  parameter.label = "Ranges";
  parameter.description = "The parts of a scan, each with its own step, bandwidth and time per point.";
  parameter.type = Type::table;
  parameter.shapes_data = true;
  parameter.tag = "receiver.scan";
  parameter.log_scale = true;
  for(auto const &column : number_columns) {
    parameter.columns.emplace_back(column.id);
    parameter.column_labels.emplace_back(column.label);
    parameter.column_units.emplace_back(column.unit);
    parameter.column_choices.emplace_back();
  }
  for(auto const &column : offered(limits)) {
    parameter.columns.emplace_back(column.id);
    parameter.column_labels.emplace_back(column.label);
    parameter.column_units.emplace_back();
    parameter.column_choices.push_back(limits.*column.options);
  }
  return parameter;
}

Table to_table(std::span<ScanRange const> ranges, ScanLimits const &limits) {
  Table table;
  table.columns = scan_ranges_parameter(limits).columns;
  table.rows.reserve(ranges.size());
  for(auto const &range : ranges) {
    std::vector<Scalar> cells;
    cells.reserve(table.columns.size());
    for(auto const &column : number_columns) {
      cells.emplace_back(range.*column.cell);
    }
    for(auto const &column : offered(limits)) {
      cells.emplace_back(range.*column.cell);
    }
    table.rows.push_back(std::move(cells));
  }
  return table;
}

std::expected<std::vector<ScanRange>, std::string> scan_ranges_from(Table const &table, ScanLimits const &limits) {
  if(table.rows.empty() || table.rows.size() > limits.max_ranges) {
    return std::unexpected(std::format("a scan has 1 to {} ranges", limits.max_ranges));
  }
  std::vector<ScanRange> ranges;
  ranges.reserve(table.rows.size());
  for(auto const row : iota(std::size_t{0}, table.rows.size())) {
    auto range = range_of(table, row, limits);
    if(!range.has_value()) {
      return std::unexpected(range.error());
    }
    ranges.push_back(std::move(*range));
  }
  std::ranges::stable_sort(ranges, {}, &ScanRange::start_hz);
  double free_from = limits.frequency.min;
  double points = 0;
  for(auto &range : ranges) {
    double const width = range.stop_hz - range.start_hz;
    range.start_hz = std::max(range.start_hz, free_from);
    if(range.stop_hz <= range.start_hz) {
      range.stop_hz = std::min(range.start_hz + width, limits.frequency.max);
    }
    if(range.stop_hz <= range.start_hz) {
      return std::unexpected("no room for a range above the others");
    }
    range.step_hz = std::clamp(range.step_hz, min_step_hz, range.stop_hz - range.start_hz);
    free_from = range.stop_hz;
    points += std::floor((range.stop_hz - range.start_hz) / range.step_hz) + 1;
  }
  if(points > static_cast<double>(max_scan_points)) {
    return std::unexpected(std::format("the ranges have {:.0f} points together, at most {} are possible", points, max_scan_points));
  }
  return ranges;
}

std::vector<double> scan_frequencies(ScanRange const &range) {
  auto const steps = static_cast<std::size_t>(std::floor((range.stop_hz - range.start_hz) / range.step_hz));
  return iota(std::size_t{0}, steps + 1) |
         std::views::transform([&range](std::size_t step) { return range.start_hz + (static_cast<double>(step) * range.step_hz); }) |
         std::ranges::to<std::vector>();
}

} // namespace rfbench::device
