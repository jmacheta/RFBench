#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "jobs_internal.hpp"
#include "rfbench/measure/measurements.hpp"
#include "rfbench/transport/contract.hpp"
#include "sweep_calls_internal.hpp"
#include "tone_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double default_settle_ms = 100;
constexpr double weak_db = 10; // above the reading without the tone
constexpr double compression_db = 1;
constexpr double frequency_tolerance = 1e-6;

struct ResponseRequest {
  bool levels = false; // steps the level at one frequency, else the frequency at one level
  bool logarithmic = false;
  double start = 0;
  double stop = 0;
  double fixed = 0; // dBm or Hz
  std::size_t points = 0;
  std::chrono::milliseconds settle{0};
  std::vector<measure::ResponseReading> reference; // ascending by x, empty without one
};

constexpr std::size_t most_points = 1001;

std::optional<std::vector<measure::ResponseReading>> parse_reference(nlohmann::json const &points) {
  if(points.is_null()) {
    return std::vector<measure::ResponseReading>{};
  }
  if(!points.is_array() || points.size() > most_points) {
    return std::nullopt;
  }
  std::vector<measure::ResponseReading> out;
  for(auto const &point : points) {
    auto const has = [&point](char const *key) { return point.contains(key) && point[key].is_number(); };
    if(!has("x") || !has("in") || !has("out")) {
      return std::nullopt;
    }
    out.push_back({.x = point["x"].get<double>(), .in = point["in"].get<double>(), .out = point["out"].get<double>()});
  }
  if(!std::ranges::is_sorted(out, {}, &measure::ResponseReading::x)) {
    return std::nullopt;
  }
  return out;
}

std::expected<ResponseRequest, std::string> parse_response_request(nlohmann::json const &params) {
  constexpr double default_points = 51;
  constexpr double longest_settle_ms = 10000;
  ResponseRequest out;
  auto const sweep = params.value("sweep", nlohmann::json("frequency"));
  if(sweep != "frequency" && sweep != "level") {
    return std::unexpected("sweep is not frequency or level");
  }
  out.levels = sweep == "level";
  out.logarithmic = !out.levels && params.value("log", nlohmann::json(false)) == true;
  std::string problem;
  auto const number = [&](char const *key, std::optional<double> fallback) {
    constexpr double any = std::numeric_limits<double>::infinity();
    auto const read = number_within(params, key, -any, any);
    auto const value = read.has_value() ? read->or_else([&] { return fallback; }) : std::nullopt;
    if(!value.has_value()) {
      problem = std::string{key} + " is not a number";
    }
    return value.value_or(0);
  };
  out.start = number("start", std::nullopt);
  out.stop = number("stop", std::nullopt);
  out.fixed = number(out.levels ? "frequency_hz" : "level_dbm", std::nullopt);
  if(out.levels && problem.empty() && !(out.fixed > 0)) {
    return std::unexpected("frequency_hz is not above 0");
  }
  double const points = number("points", default_points);
  double const settle = number("settle_ms", default_settle_ms);
  if(!problem.empty()) {
    return std::unexpected(problem);
  }
  if(!(out.start < out.stop) || (!out.levels && out.start <= 0)) {
    return std::unexpected("start is not below stop");
  }
  if(points < 2 || points > most_points) {
    return std::unexpected(std::format("points is not within 2-{}", most_points));
  }
  if(settle < 0 || settle > longest_settle_ms) {
    return std::unexpected("settle_ms is out of range");
  }
  auto reference = parse_reference(params.value("reference", nlohmann::json()));
  if(!reference.has_value()) {
    return std::unexpected("reference is not a list of points, ascending by x");
  }
  out.reference = std::move(*reference);
  out.points = static_cast<std::size_t>(points);
  out.settle = std::chrono::milliseconds{static_cast<int>(settle)};
  return out;
}

std::vector<double> steps_of(ResponseRequest const &request) RFBENCH_PRE(request.points > 1 && request.start < request.stop) {
  if(request.logarithmic) {
    return measure::log_grid(request.start, request.stop, request.points);
  }
  std::vector<double> out;
  for(std::size_t const index : iota(std::size_t{0}, request.points)) {
    out.push_back(request.start + ((request.stop - request.start) * static_cast<double>(index) / static_cast<double>(request.points - 1)));
  }
  return out;
}

} // namespace

class DeviceManager::Impl::ResponseSequence {
public:
  ResponseSequence(DeviceManager::Impl &manager, std::shared_ptr<Job> run, JobCalls::Entry receiving, JobCalls::Entry generating, LevelReceiver with,
                   ResponseRequest request)
      : tone(manager, std::move(run), std::move(receiving), std::move(generating), std::move(with), request.settle), request(std::move(request)) {}

  void operator()() {
    auto result = JobCalls::guarded([this] { return sweep(); });
    std::string const problem = tone.restore();
    tone.calls.finish(std::move(result), problem, {tone.sdr, tone.generator});
  }

private:
  Result<nlohmann::json> sweep() {
    if(auto const done = tone.prepare_generator(); !done) {
      return std::unexpected(done.error());
    }
    if(auto const done = tone.prepare_receiver(); !done) {
      return std::unexpected(done.error());
    }
    if(auto const done = check_ranges(); !done) {
      return std::unexpected(done.error());
    }
    auto const steps = steps_of(request);
    if(auto const done = first(steps.front()); !done) {
      return std::unexpected(done.error());
    }
    for(auto const &[index, step] : enumerate(steps)) {
      if(auto const done = measure(step, static_cast<std::size_t>(index) + 1); !done) {
        return std::unexpected(done.error());
      }
    }
    nlohmann::json out{
        {"sweep", request.levels ? "level" : "frequency"}, {"unit", unit}, {"floor", floor}, {"points", std::move(points)}, {"compression", nullptr}};
    if(auto const found = request.levels ? measure::compression_point(levels, compression_db) : std::nullopt; found.has_value()) {
      out["compression"] = {{"db", compression_db}, {"gain_db", found->gain_db}, {"in", found->in}, {"out", found->out}};
    }
    return out;
  }

  Result<void> check_ranges() {
    device::Lock const lock{tone.calls.manager.mutex};
    constexpr double unbounded = 1e12;
    auto hears = std::pair{0.0, unbounded};
    if(auto const *const tune = device::find_parameter(tone.sdr->cache.schema.parameters, tone.receiver.tune); tune != nullptr) {
      hears = limits_of(*tune, hears.first, hears.second);
    }
    auto const sends = limits_of(tone.source.frequency, 0, unbounded);
    auto const gives = limits_of(tone.source.level, -unbounded, unbounded);
    std::pair const frequencies{std::max(hears.first, sends.first), std::min(hears.second, sends.second)};
    auto const within = [](std::pair<double, double> const &range, double low, double high) { return low >= range.first && high <= range.second; };
    std::pair const steps{request.start, request.stop};
    std::pair const fixed{request.fixed, request.fixed};
    auto const &[low_hz, high_hz] = request.levels ? fixed : steps;
    auto const &[low_dbm, high_dbm] = request.levels ? steps : fixed;
    if(!within(frequencies, low_hz, high_hz)) {
      return failed(Code::invalid_argument, std::format("the devices share {:g} to {:g} MHz", frequencies.first / 1e6, frequencies.second / 1e6));
    }
    if(!within(gives, low_dbm, high_dbm)) {
      return failed(Code::invalid_argument, std::format("the generator gives {:g} to {:g} dBm", gives.first, gives.second));
    }
    return {};
  }

  Result<void> set_tone(double step) {
    double const freq_hz = request.levels ? request.fixed : step;
    double const level = request.levels ? step : request.fixed;
    return taken(
        tone.calls.write(tone.generator, {{tone.source.level.id, Value{level}}, {tone.source.frequency.id, Value{freq_hz}}}, Accept::coerced));
  }

  // What the receiver reads without the tone, then the output goes on.
  Result<void> first(double step) {
    if(auto const done = set_tone(step); !done) {
      return done;
    }
    double const freq_hz = request.levels ? request.fixed : step;
    if(auto const done = tone.tune(freq_hz); !done) {
      return done;
    }
    auto const quiet = tone.reading(freq_hz);
    if(!quiet) {
      return std::unexpected(quiet.error());
    }
    floor = quiet->level;
    unit = quiet->unit;
    return taken(tone.calls.write(tone.generator, {{tone.source.output, Value{true}}}, Accept::exact));
  }

  Result<void> measure(double step, std::size_t number) {
    if(auto const done = set_tone(step); !done) {
      return done;
    }
    auto const freq_hz = tone.read_number(tone.generator, tone.source.frequency.id);
    if(!freq_hz) {
      return std::unexpected(freq_hz.error());
    }
    auto const level = tone.read_number(tone.generator, tone.source.level.id);
    if(!level) {
      return std::unexpected(level.error());
    }
    double const asked = request.levels ? request.fixed : step;
    if(!(std::abs(*freq_hz - asked) <= asked * frequency_tolerance)) {
      return failed(Code::device_error, std::format("the generator set {:g} Hz instead of {:g} Hz", *freq_hz, asked));
    }
    if(!request.levels) {
      if(auto const done = tone.tune(*freq_hz); !done) {
        return done;
      }
    }
    auto const heard = tone.reading(*freq_hz);
    if(!heard) {
      return std::unexpected(heard.error());
    }
    nlohmann::json flags = nlohmann::json::array();
    if(heard->clipped) {
      flags.push_back("overload");
    }
    if(heard->level < floor + weak_db) {
      flags.push_back("weak");
    } else {
      levels.emplace_back(*level, heard->level);
    }
    measure::ResponseReading const reading{.x = request.levels ? *level : *freq_hz, .in = *level, .out = heard->level};
    nlohmann::json point{
        {"x", reading.x}, {"in", reading.in}, {"out", reading.out}, {"gain", measure::response_gain(reading)}, {"flags", std::move(flags)}};
    if(auto const above = measure::gain_against(request.reference, reading); above.has_value()) {
      point["against"] = *above;
    }
    points.push_back(point);
    std::string const note = request.levels ? std::format("{:g} dBm", *level) : std::format("{:g} MHz", *freq_hz / 1e6);
    tone.calls.tell_client("operation.progress", {{"operation", tone.calls.run->operation},
                                                  {"fraction", static_cast<double>(number) / static_cast<double>(request.points)},
                                                  {"note", note},
                                                  {"point", std::move(point)}});
    return {};
  }

  ToneCalls tone;
  ResponseRequest request;
  double floor = 0;
  std::string unit;
  nlohmann::json points = nlohmann::json::array();
  std::vector<std::pair<double, double>> levels; // dBm in, read out, without the weak ones
};

Answer DeviceManager::Impl::response_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto receiver = response_receiver(entry->cache.schema);
  if(!receiver.has_value()) {
    return refused("unsupported", entry->id + " has no spectrum whose center it can set");
  }
  if(!receiver->sweeps() && level_input(*receiver, entry->cache.values).both) {
    return refused("bad_request", "set the receiver to one channel first");
  }
  auto const request = parse_response_request(params);
  if(!request.has_value()) {
    return refused("bad_request", request.error());
  }
  auto const name = params.find("generator");
  if(name == params.end() || !name->is_string()) {
    return refused("bad_request", "there is no generator");
  }
  auto const found = find_entry(name->get<std::string>());
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  auto const &generator = *found;
  if(generator == entry || !generates(generator->cache.schema)) {
    return refused("unsupported", generator->id + " is not a generator");
  }
  if(auto why = occupied(*generator); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto run = new_job(client, entry, {.kind = "response", .stream = receiver->stream, .corrected = receiver->sweeps()}, generator);
  // The thread needs the mutex for its first event, so the answer is queued before that.
  jobs.emplace_back(run, std::jthread{ResponseSequence{*this, run, entry, generator, std::move(*receiver), *request}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
