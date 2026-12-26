// The strongest signal at the input, from the lowest sensitivity up. Without one the device gets its settings back.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "measure_requests_internal.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double clear_db = 15;      // a signal stands so far above the median of the sweep
constexpr double step_db = 10;       // of the attenuation or gain, the reference level's grid and its distance to the signal
constexpr double same_level_db = 5;  // a signal at the input keeps its level when the attenuation changes
constexpr double top_reference = 30; // dBm
constexpr double narrowest_span_hz = 1e6;
constexpr double image_span_hz = 100e6; // a removal of images that takes time is on from here down
constexpr double width_share = 10;      // the span is so many times the signal's width
constexpr std::size_t most_candidates = 20;
constexpr std::size_t most_tried = 5; // the others are images

struct Peak {
  double x = 0;
  double level = 0;
};

struct Look {
  std::vector<double> axis;
  std::vector<double> levels;
  std::vector<Peak> peaks; // the highest first, all `clear_db` above the median
  std::string channel;
  std::string unit;
  double floor = 0;
  bool overload = false;
  bool zero = false; // a line at 0 Hz, the receiver's own oscillator, was taken off the peaks

  [[nodiscard]] double spacing() const { return axis.size() < 2 ? 0 : (axis.back() - axis.front()) / static_cast<double>(axis.size() - 1); }

  // The highest within two points.
  [[nodiscard]] double level_at(double frequency) const {
    double best = floor;
    for(std::size_t point = 0; point < axis.size(); ++point) {
      if(std::abs(axis[point] - frequency) <= 2 * spacing()) {
        best = std::max(best, levels[point]);
      }
    }
    return best;
  }

  // Of what stays above half the way down to the median, at most 20 dB below the peak.
  [[nodiscard]] double width_at(Peak const &peak) const {
    double const edge = std::max(peak.level - 20, (peak.level + floor) / 2);
    auto const top = static_cast<std::size_t>(std::ranges::find(axis, peak.x) - axis.begin());
    RFBENCH_ASSERT(top < axis.size());
    std::size_t low = top;
    std::size_t high = top;
    while(low > 0 && levels[low - 1] > edge) {
      --low;
    }
    while(high + 1 < levels.size() && levels[high + 1] > edge) {
      ++high;
    }
    return axis[high] - axis[low] + spacing();
  }
};

std::optional<Look> look_at(device::Frame const &frame) {
  auto const &channel = frame.channels.front();
  auto const *const levels = std::get_if<std::vector<float>>(&channel.data);
  if(levels == nullptr || levels->size() < 3 || !channel.unit.starts_with("dB")) {
    return std::nullopt;
  }
  Look out{.axis = frequencies_of(frame, levels->size()),
           .levels = {levels->begin(), levels->end()},
           .peaks = {},
           .channel = channel.id,
           .unit = channel.unit,
           .floor = 0,
           .overload = frame.overload,
           .zero = false};
  if(out.axis.size() != out.levels.size()) {
    return std::nullopt;
  }
  std::ranges::replace_if(out.levels, [](double level) { return !std::isfinite(level); }, -std::numeric_limits<double>::infinity());
  auto sorted = out.levels;
  auto const middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
  std::ranges::nth_element(sorted, middle);
  out.floor = *middle;
  for(std::size_t point = 0; point < out.levels.size(); ++point) {
    double const level = out.levels[point];
    bool const rises = point == 0 || level > out.levels[point - 1];
    bool const falls = point + 1 == out.levels.size() || level >= out.levels[point + 1];
    if(rises && falls && level >= out.floor + clear_db) {
      out.peaks.push_back({.x = out.axis[point], .level = level});
    }
  }
  std::ranges::stable_sort(out.peaks, std::ranges::greater{}, &Peak::level);
  out.peaks.resize(std::min(out.peaks.size(), most_candidates));
  return out;
}

std::pair<double, double> ends_of(device::Schema const &schema, device::Id const &id) {
  std::pair out{std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
  if(auto const *const parameter = device::find_parameter(schema.parameters, id); parameter != nullptr) {
    for(auto const &range : parameter->ranges) {
      out = {std::min(out.first, range.min), std::max(out.second, range.max)};
    }
    for(double const value : parameter->allowed) {
      out = {std::min(out.first, value), std::max(out.second, value)};
    }
  }
  return out;
}

// dBm as a level in `unit`, in 50 ohm; none for a relative or linear one.
std::optional<double> from_dbm(double level, std::string const &unit) {
  constexpr std::array<std::pair<char const *, double>, 4> offsets{{{"dBm", 0}, {"dBµV", 107}, {"dBuV", 107}, {"dBmV", 47}}};
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(offsets, unit, &std::pair<char const *, double>::first);
  return found == offsets.end() ? std::nullopt : std::optional{level + found->second};
}

// The start settings, without the window, the outputs and what an expert set.
Values start_values(device::Schema const &schema, Sweeper const &sweeper) {
  Values out = device::preset_values(schema);
  std::erase_if(out, [&](auto const &change) {
    auto const &id = change.first;
    auto const *const parameter = device::find_parameter(schema.parameters, id);
    return id == sweeper.start || id == sweeper.stop || (sweeper.center && id == sweeper.center->id) || (sweeper.span && id == sweeper.span->id) ||
           id.starts_with("generator.") || id.starts_with("calibration.") || parameter->advanced;
  });
  return out;
}

} // namespace

class DeviceManager::Impl::AutosetSequence : private DeviceManager::Impl::SweepCalls {
public:
  AutosetSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry entry, Sweeper sweeper, device::Schema schema,
                  std::string stream)
      : SweepCalls(manager, std::move(run), std::move(entry), std::move(sweeper)), schema(std::move(schema)), stream_id(std::move(stream)) {}

  void operator()() {
    auto result = search();
    bool const found = result.has_value() && (*result)["found"] == true;
    std::string const problem = found ? std::string{} : restore();
    finish(std::move(result), problem, {entry});
  }

private:
  Result<nlohmann::json> search() {
    range = {ends_of(schema, sweeper.start).first, ends_of(schema, sweeper.stop).second};
    if(!(range.first < range.second)) {
      return failed(Code::unsupported, entry->id + " states no frequency range");
    }
    if(auto const ready = prepare(); !ready) {
      return std::unexpected(ready.error());
    }
    looks.resize(std::max<std::size_t>(steps.size(), 1));
    for(std::size_t step = 0; step < looks.size(); ++step) {
      auto const signals = signals_at(step);
      if(!signals) {
        return std::unexpected(signals.error());
      }
      for(Peak const &one : *signals | std::views::take(most_tried)) {
        auto result = approach(one);
        if(!result || result->has_value()) {
          return result.and_then([](auto found) -> Result<nlohmann::json> { return std::move(*found); });
        }
      }
    }
    return nlohmann::json{{"found", false}};
  }

  Result<void> prepare() {
    Values setup = start_values(schema, sweeper);
    plan_steps();
    std::vector<device::Id> ids;
    for(auto const &[id, value] : setup) {
      ids.push_back(id);
    }
    for(auto const &[target, automatic] : sweeper.automatic) {
      ids.push_back(target);
    }
    if(!stepped.empty()) {
      ids.push_back(stepped);
    }
    if(images != nullptr) {
      ids.push_back(images->id);
    }
    if(auto const done = remember(std::move(ids)); !done) {
      return done;
    }
    std::erase_if(setup, [&](auto const &change) { return change.first == stepped; });
    if(!steps.empty()) { // together with the settings: no sweep runs at the full sensitivity
      add_step(setup, 0);
    }
    add_rbw(setup, range.second - range.first);
    add_images(setup, range.second - range.first);
    return set_window(range.first, range.second, std::move(setup));
  }

  // The attenuation from its highest value down, never to 0, else the gain from its lowest value up, never to the top.
  void plan_steps() {
    if(auto const attenuation = setting("attenuation")) {
      stepped = *attenuation;
      auto const [low, high] = ends_of(schema, stepped);
      for(int count = 0; high - (count * step_db) > std::max(low, 0.0); ++count) {
        steps.push_back(high - (count * step_db));
      }
    } else if(device::find_parameter(schema.parameters, "gain") != nullptr) {
      stepped = "gain";
      attenuates = false;
      auto const [low, high] = ends_of(schema, stepped);
      for(int count = 0; low + (count * step_db) < high; ++count) {
        steps.push_back(low + (count * step_db));
      }
    }
    if(steps.empty()) {
      stepped.clear();
    }
  }

  void add_step(Values &changes, std::size_t step) const RFBENCH_PRE(step < steps.size()) {
    if(auto const found = sweeper.automatic.find(stepped); found != sweeper.automatic.end()) {
      std::erase_if(changes, [&](auto const &change) { return change.first == found->second; });
      changes.emplace_back(found->second, Value{false});
    }
    changes.emplace_back(stepped, Value{steps[step]});
    auto const reference = setting("ref_level");
    auto const *const parameter = reference ? device::find_parameter(schema.parameters, *reference) : nullptr;
    if(attenuates && parameter != nullptr && parameter->shapes_data) { // it sets the input range too
      if(auto const level = from_dbm(std::min(steps[step] - step_db, top_reference), parameter->unit)) {
        std::erase_if(changes, [&](auto const &change) { return change.first == parameter->id; });
        changes.emplace_back(parameter->id, Value{*level});
      }
    }
  }

  // Without an automatic one two points share an RBW; one without a range the device fits to the window itself.
  void add_rbw(Values &changes, double span) const {
    auto const rbw = setting("rbw");
    if(!rbw || sweeper.automatic.contains(*rbw) || !sweeper.points) {
      return;
    }
    auto const *const count = device::find_value(before, sweeper.points->id);
    double const points = count == nullptr ? 0 : device::as_number(*count).value_or(0);
    auto const [low, high] = ends_of(schema, *rbw);
    if(points > 1 && low < high) {
      std::erase_if(changes, [&](auto const &change) { return change.first == *rbw; });
      changes.emplace_back(*rbw, Value{std::min(std::max(2 * span / points, low), high)});
    }
  }

  void add_images(Values &changes, double span) const {
    if(images != nullptr) {
      std::erase_if(changes, [&](auto const &change) { return change.first == images->id; });
      changes.emplace_back(images->id, Value{span <= image_span_hz});
    }
  }

  Result<Look> look() {
    auto const frame = take_sweep();
    if(!frame) {
      return std::unexpected(frame.error());
    }
    auto seen = look_at(**frame);
    if(!seen) {
      return failed(Code::invalid_argument, entry->id + " delivers no spectrum in dB");
    }
    return std::move(*seen);
  }

  Result<void> go_to(std::size_t step) {
    if(step == at || steps.empty()) {
      return {};
    }
    Values changes;
    add_step(changes, step);
    if(auto const done = set(std::move(changes)); !done) {
      return done;
    }
    at = step;
    return {};
  }

  // Back to the whole range after a candidate that was no signal.
  Result<void> widen() {
    if(whole) {
      return {};
    }
    double const span = range.second - range.first;
    Values changes;
    add_rbw(changes, span);
    add_images(changes, span);
    whole = true;
    return set_window(range.first, range.second, std::move(changes));
  }

  // One sweep of the whole range per step.
  Result<Look const *> look_with(std::size_t step) RFBENCH_PRE(step < looks.size()) {
    auto &held = looks[step];
    if(!held) {
      tell(std::format("whole range{}", steps.empty() ? "" : std::format(", {} {:g} dB", attenuates ? "attenuation" : "gain", steps[step])),
           static_cast<double>(step) / static_cast<double>(looks.size() + 1));
      if(auto const done = go_to(step).and_then([&] { return widen(); }); !done) {
        return std::unexpected(done.error());
      }
      auto seen = look();
      if(!seen) {
        return std::unexpected(seen.error());
      }
      held.emplace(std::move(*seen));
    }
    return &*held;
  }

  // What the receiver makes itself follows the attenuation or stays where the gain moves it: the step beside this one tells.
  Result<std::vector<Peak>> signals_at(std::size_t step) {
    auto const seen = look_with(step);
    if(!seen) {
      return std::unexpected(seen.error());
    }
    Look const &here = **seen;
    if(here.peaks.empty() || looks.size() == 1) {
      return here.peaks;
    }
    // An overloaded receiver tells nothing: then the step before.
    bool const back = step > 0 && (here.overload || step + 1 == looks.size());
    std::size_t other = back ? step - 1 : step + 1;
    auto beside = look_with(other);
    if(beside && (*beside)->overload && step > 0) {
      other = step - 1;
      beside = look_with(other);
    }
    if(!beside) {
      return std::unexpected(beside.error());
    }
    Look const &less = other > step ? here : **beside; // sensitive
    Look const &more = other > step ? **beside : here;
    double const rise = attenuates ? -same_level_db : same_level_db;
    std::vector<Peak> real;
    std::ranges::copy_if(here.peaks, std::back_inserter(real),
                         [&](Peak const &peak) { return (more.overload && step == 0) || more.level_at(peak.x) - less.level_at(peak.x) > rise; });
    if(real.empty()) {
      return real;
    }
    if(auto const done = go_to(here.overload && step > 0 ? step - 1 : step); !done) {
      return std::unexpected(done.error());
    }
    return real;
  }

  Result<Look> look_around(double center, double span) {
    double const low = std::clamp(center - (span / 2), range.first, range.second - span);
    Values changes;
    add_rbw(changes, span);
    add_images(changes, span);
    whole = false;
    if(auto const done = set_window(low, low + span, std::move(changes)); !done) {
      return std::unexpected(done.error());
    }
    auto seen = look();
    if(seen && seen->axis.front() < seen->spacing()) {
      seen->zero = std::erase_if(seen->peaks, [&](Peak const &peak) { return peak.x <= seen->axis[2]; }) > 0;
    }
    return seen;
  }

  // None for an image of the receiver or its line at 0 Hz.
  Result<std::optional<nlohmann::json>> approach(Peak signal) {
    double span = range.second - range.first;
    std::optional<Look> seen;
    auto const &whole_look = looks[at];
    double spacing = whole_look ? whole_look->spacing() : 0;
    for(int round = 1; span > narrowest_span_hz; ++round) {
      double const next = std::max(span / 10, narrowest_span_hz);
      tell(std::format("{:.6g} MHz", signal.x / 1e6), 1 - std::pow(0.5, round + 1));
      auto closer = look_around(signal.x, next);
      if(!closer) {
        return std::unexpected(closer.error());
      }
      auto const same = std::ranges::find_if(closer->peaks, [&](Peak const &peak) { return std::abs(peak.x - signal.x) <= 3 * spacing; });
      bool const image = images != nullptr && next <= image_span_hz && span > image_span_hz;
      if(same == closer->peaks.end() && (image || closer->zero)) {
        return std::optional<nlohmann::json>{};
      }
      if(same == closer->peaks.end()) { // too wide for this span, or gone
        return done_at(signal, span);
      }
      signal = *same;
      span = next;
      spacing = closer->spacing();
      double const width = closer->width_at(signal);
      seen = std::move(*closer);
      if(width * width_share > span) {
        break;
      }
    }
    double const wanted = seen ? std::max(seen->width_at(signal) * width_share, narrowest_span_hz) : span;
    return done_at(signal, std::min(wanted, range.second - range.first));
  }

  // None when it is gone.
  Result<std::optional<nlohmann::json>> done_at(Peak signal, double span) {
    auto const last = look_around(signal.x, span);
    if(!last) {
      return std::unexpected(last.error());
    }
    auto const there = std::ranges::find_if(last->peaks, [&](Peak const &peak) { return std::abs(peak.x - signal.x) <= span / width_share; });
    if(there == last->peaks.end()) {
      return std::optional<nlohmann::json>{};
    }
    signal = *there;
    auto const reference = setting("ref_level");
    auto const *const parameter = reference ? device::find_parameter(schema.parameters, *reference) : nullptr;
    if(parameter != nullptr && parameter->unit == last->unit) {
      if(auto const done = set({{parameter->id, Value{std::ceil((signal.level + step_db) / step_db) * step_db}}}); !done) {
        return std::unexpected(done.error());
      }
    }
    return nlohmann::json{{"found", true},      {"frequency", signal.x}, {"level", signal.level},
                          {"unit", last->unit}, {"stream", stream_id},   {"channel", last->channel}};
  }

  void tell(std::string const &note, double fraction) {
    tell_client("operation.progress", {{"operation", run->operation}, {"fraction", fraction}, {"note", note}});
  }

  device::Schema schema;
  std::string stream_id;
  std::pair<double, double> range;
  device::Id stepped;        // the attenuation or the gain, "" without either
  std::vector<double> steps; // from the least sensitive
  bool attenuates = true;
  device::Parameter const *images = device::find_tagged(schema.parameters, "spectrum.image_rejection");
  std::size_t at = 0;
  bool whole = true;                      // the window
  std::vector<std::optional<Look>> looks; // of the whole range, by step
};

Answer DeviceManager::Impl::autoset_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry,
                                          [[maybe_unused]] nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto const &schema = entry->cache.schema;
  auto sweeper = Sweeper::of(schema);
  auto const stream =
      std::ranges::find_if(schema.streams, [](device::Stream const &one) { return one.kind == device::StreamKind::trace && one.source.empty(); });
  if(!sweeper || stream == schema.streams.end() || device::find_tagged(schema.parameters, "vna.parameters") != nullptr) {
    return refused("unsupported", entry->id + " has no swept spectrum with a start and a stop it can set");
  }
  auto run = new_run(client, entry);
  run->kind = "auto set";
  {
    device::Lock const lock{run->mutex};
    run->stream = stream->id;
  }
  calibrations.emplace_back(run, std::jthread{AutosetSequence{*this, run, entry, std::move(*sweeper), schema, stream->id}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
