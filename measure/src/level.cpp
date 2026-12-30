#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <variant>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/level.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The rounding a grid's computed x may carry past the calibrated range's edge.
constexpr double edge_tolerance = 1e-9;
constexpr double gain_tolerance_db = 1e-6;

std::string text_of(device::Frame const &frame, std::string const &id) {
  auto const *const held = device::find_value(frame.provenance, id);
  auto const *const text = held == nullptr ? nullptr : std::get_if<std::string>(held);
  return text == nullptr ? std::string{} : *text;
}

// And the prefix of its parameters' ids.
std::pair<std::string, std::string> input_of(device::Frame const &frame, device::Schema const &schema, std::string_view channel) {
  auto const *const select = device::find_tagged(schema.parameters, "iq.receiver");
  if(select == nullptr) {
    return {};
  }
  std::string receiver = text_of(frame, select->id);
  auto const chosen = std::ranges::find(select->choices, receiver, &device::Choice::id);
  if(chosen == select->choices.end() || chosen->tag_value != "both") {
    return {std::move(receiver), ""};
  }
  // the other choices are the receivers, in the order of the channels
  bool const second = channel.ends_with("[2]");
  std::size_t skip = second ? 1 : 0;
  for(auto const &choice : select->choices) {
    if(choice.tag_value != "both" && skip-- == 0) {
      return {choice.id, second ? "rx[2]." : ""};
    }
  }
  return {};
}

std::string hz_text(double at_hz) { return std::format("{:.4g} MHz", at_hz / 1e6); }

/** `input` is input_of the channel. */
LevelCurve const *curve_of(device::Frame const &frame, device::Schema const &schema, std::pair<std::string, std::string> const &input,
                           LevelCalibration const &calibration) {
  auto const &[receiver, prefix] = input;
  auto const port = std::ranges::find_if(
      schema.parameters, [&](device::Parameter const &one) { return one.tag == "iq.antenna" && device::receiver_prefix(one.id) == prefix; });
  std::string const antenna = port == schema.parameters.end() ? std::string{} : text_of(frame, port->id);
  auto const curve =
      std::ranges::find_if(calibration.curves, [&](LevelCurve const &one) { return one.receiver == receiver && one.antenna == antenna; });
  return curve == calibration.curves.end() ? nullptr : &*curve;
}

using Table = std::vector<std::pair<double, double>>;

// A curve at the set gains, made once per channel and frame.
struct CurveAt {
  struct Step {
    std::string element;
    std::optional<double> value; // the set gain; nullopt: none
    Table over_f;                // Hz -> dB off the reference
  };
  Table points;            // Hz -> K, without the doubtful points
  std::vector<Step> steps; // the elements off their reference or without a value
};

CurveAt curve_at(LevelCurve const &curve, std::map<std::string, double> const &gains) {
  CurveAt out;
  out.points.reserve(curve.points.size());
  for(auto const &point : curve.points) {
    if(point.flags.empty()) { // a doubtful point is kept to be shown, never used
      out.points.emplace_back(point.hz, point.k_db);
    }
  }
  for(auto const &[element, reference] : curve.reference) {
    auto const value = gains.find(element);
    if(value == gains.end()) {
      out.steps.push_back({.element = element, .value = std::nullopt, .over_f = {}});
      continue;
    }
    if(std::abs(value->second - reference) <= gain_tolerance_db) {
      continue;
    }
    CurveAt::Step step{.element = element, .value = value->second, .over_f = {}};
    for(auto const &table : curve.gains) {
      if(table.element != element) {
        continue;
      }
      // a table without this value (too weak there) bounds the range only at its ends
      if(auto const delta = interpolate(table.steps, value->second, false); delta.has_value()) {
        step.over_f.emplace_back(table.hz, *delta);
      }
    }
    out.steps.push_back(std::move(step));
  }
  return out;
}

std::expected<double, std::string> k_at(CurveAt const &curve, double at_hz) {
  auto k_db = interpolate(curve.points, at_hz, true);
  if(!k_db.has_value()) {
    if(curve.points.empty()) {
      return std::unexpected("the calibration has no points");
    }
    auto const *const side = at_hz < curve.points.front().first ? " is below" : " is above";
    return std::unexpected(hz_text(at_hz) + side + " the calibrated range (" + hz_text(curve.points.front().first) + " to " +
                           hz_text(curve.points.back().first) + ")");
  }
  for(auto const &step : curve.steps) {
    if(!step.value.has_value()) {
      return std::unexpected("no value of " + step.element);
    }
    auto const delta = interpolate(step.over_f, at_hz, true);
    if(!delta.has_value()) {
      return std::unexpected(std::format("{} {:g} dB is not calibrated here", step.element, *step.value));
    }
    *k_db -= *delta;
  }
  return *k_db;
}

// Or says why it stays in dBFS.
LevelChannel correct_channel(device::Channel &channel, device::Frame const &frame, device::Schema const &schema, std::vector<double> const &coords,
                             LevelCalibration const &calibration) {
  LevelChannel out{.id = channel.id, .covered = false, .why = {}, .offset_db = 0};
  auto &values = std::get<std::vector<float>>(channel.data);
  auto const input = input_of(frame, schema, channel.id);
  std::string const &prefix = input.second;
  auto const *const curve = curve_of(frame, schema, input, calibration);
  if(curve == nullptr) {
    out.why = "not calibrated for this receiver and antenna";
    return out;
  }
  std::map<std::string, double> gains;
  for(auto const &[element, value] : curve->reference) {
    auto const *const held = device::find_value(frame.provenance, prefix + element);
    auto const number = held == nullptr ? std::nullopt : device::as_number(*held);
    if(!number.has_value()) {
      out.why = "the frame does not say its " + element;
      return out;
    }
    gains[element] = *number;
  }
  CurveAt const at_gains = curve_at(*curve, gains);
  std::vector<double> k_db(values.size());
  for(auto [index, value] : enumerate(k_db)) {
    auto const found = k_at(at_gains, coords[static_cast<std::size_t>(index)]);
    if(!found.has_value()) {
      out.why = found.error();
      return out;
    }
    value = *found;
  }
  if(k_db.empty()) {
    out.why = "the frame has no points";
    return out;
  }
  for(auto [index, value] : enumerate(values)) {
    value = static_cast<float>(value + k_db[static_cast<std::size_t>(index)]);
  }
  channel.unit = "dBm";
  out.covered = true;
  out.offset_db = k_db[k_db.size() / 2];
  return out;
}

} // namespace

// `points` ascend; x is over log when `logarithmic`; nothing outside.
std::optional<double> interpolate(std::span<std::pair<double, double> const> points, double where, bool logarithmic) {
  if(points.empty()) {
    return std::nullopt;
  }
  double const slack = edge_tolerance * std::max(std::abs(where), 1.0);
  if(where < points.front().first - slack || where > points.back().first + slack) {
    return std::nullopt;
  }
  RFBENCH_ASSERT(points.front().first <= points.back().first);
  double const inside = std::clamp(where, points.front().first, points.back().first);
  auto const found = std::ranges::lower_bound(points, inside, {}, &std::pair<double, double>::first);
  if(found == points.begin() || found->first == inside) {
    return found->second;
  }
  auto const &left = *std::prev(found);
  RFBENCH_ASSERT(left.first < found->first && (!logarithmic || left.first > 0));
  double const part =
      logarithmic ? std::log(inside / left.first) / std::log(found->first / left.first) : (inside - left.first) / (found->first - left.first);
  return left.second + ((found->second - left.second) * part);
}

namespace {

std::optional<double> step_of(std::span<GainTable const> tables, std::string const &element, double value) {
  auto const table = std::ranges::find(tables, element, &GainTable::element);
  if(table == tables.end()) {
    return std::nullopt;
  }
  auto const step = std::ranges::find(table->steps, value, &std::pair<double, double>::first);
  return step == table->steps.end() ? std::nullopt : std::optional<double>{step->second};
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two neighbours and the middle, each call names them
double gain_miss(std::span<GainTable const> low, std::span<GainTable const> middle, std::span<GainTable const> high) {
  double miss = 0;
  for(auto const &table : middle) {
    for(auto const &[value, delta] : table.steps) {
      auto const below = step_of(low, table.element, value);
      auto const above = step_of(high, table.element, value);
      if(below.has_value() && above.has_value()) {
        miss = std::max(miss, std::abs(delta - ((*below + *above) / 2)));
      }
    }
  }
  return miss;
}

std::expected<double, std::string> level_k(LevelCurve const &curve, double at_hz, std::map<std::string, double> const &gains) {
  return k_at(curve_at(curve, gains), at_hz);
}

std::vector<LevelChannel> apply_level(device::Frame &frame, device::Schema const &schema, LevelCalibration const &calibration) {
  std::vector<LevelChannel> out;
  if(frame.y.has_value()) {
    return out;
  }
  for(auto &channel : frame.channels) {
    auto const *const values = std::get_if<std::vector<float>>(&channel.data);
    if(values == nullptr || channel.unit != "dBFS") {
      continue;
    }
    std::vector<double> coords;
    if(frame.x.unit == "Hz") {
      coords = x_values(frame.x, values->size());
    } else { // a level over time: the received frequency
      auto center = number_of(frame, schema, "iq.center");
      if(!center.has_value()) {
        center = number_of(frame, schema, "spectrum.center");
      }
      if(!center.has_value()) {
        out.push_back({.id = channel.id, .covered = false, .why = "no center frequency in the frame", .offset_db = 0});
        continue;
      }
      auto const *const offset = device::find_value(frame.provenance, "iqv.offset");
      auto const shift = offset == nullptr ? std::nullopt : device::as_number(*offset);
      coords.assign(values->size(), *center + shift.value_or(0));
    }
    out.push_back(correct_channel(channel, frame, schema, coords, calibration));
    if(out.back().covered) { // the reference level is still in dBFS: a line relative to it takes this along
      frame.provenance.emplace_back("level_calibration." + channel.id, device::Value{out.back().offset_db});
    }
  }
  return out;
}

std::optional<Interval> level_range(device::Frame const &frame, device::Schema const &schema, LevelCalibration const &calibration) {
  auto const channel = std::ranges::find_if(frame.channels, [](device::Channel const &one) { return one.unit == "dBFS"; });
  auto const *const curve = channel == frame.channels.end() ? nullptr : curve_of(frame, schema, input_of(frame, schema, channel->id), calibration);
  if(curve == nullptr) {
    return std::nullopt;
  }
  auto good = curve->points | std::views::filter([](LevelPoint const &point) { return point.flags.empty(); });
  if(good.empty()) {
    return std::nullopt;
  }
  auto const [low, high] = std::ranges::minmax(good, {}, &LevelPoint::hz);
  return Interval{.from = low.hz, .to = high.hz};
}

std::optional<Tone> find_tone(device::Frame const &frame, double at_hz, double window_hz) {
  if(frame.channels.empty()) {
    return std::nullopt;
  }
  auto const *const values = std::get_if<std::vector<float>>(&frame.channels.front().data);
  if(values == nullptr || values->empty()) {
    return std::nullopt;
  }
  auto const coords = x_values(frame.x, values->size());
  std::optional<double> peak;
  for(auto [index, value] : enumerate(*values)) {
    if(std::abs(coords[static_cast<std::size_t>(index)] - at_hz) <= window_hz && !std::isnan(value) && (!peak.has_value() || value > *peak)) {
      peak = value;
    }
  }
  if(!peak.has_value()) {
    return std::nullopt;
  }
  std::vector<float> sorted = *values;
  std::erase_if(sorted, [](float value) { return std::isnan(value); }); // nth_element needs an ordering
  auto const middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
  std::ranges::nth_element(sorted, middle);
  return Tone{.peak_db = *peak, .floor_db = *middle};
}

std::vector<double> log_grid(double start, double stop, std::size_t const count) {
  if(count < 2) {
    return {std::sqrt(start * stop)};
  }
  std::vector<double> out(count);
  for(auto [index, value] : enumerate(out)) {
    value = start * std::pow(stop / start, static_cast<double>(index) / static_cast<double>(count - 1));
  }
  out.back() = stop;
  return out;
}

} // namespace rfbench::measure
