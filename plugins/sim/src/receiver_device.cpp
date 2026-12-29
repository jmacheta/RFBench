#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/scan_ranges.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

constexpr double min_frequency_hz = 9e3;
constexpr double max_receiver_hz = 7e9;
constexpr double min_time_s = 1e-5;
constexpr double max_time_s = 100;
constexpr double min_reading_s = 0.1;
constexpr std::size_t max_detectors = 3;
constexpr std::int64_t max_peaks = 50;
constexpr double floor_dbm = -150;
constexpr double peak_spacing = 1.05; // a peak hides the weaker ones within this ratio of its frequency

struct ReceiverDetector {
  std::string_view id;
  std::string_view label;
  std::string_view tag_value;
  double pulses_db; // what it reads of the switching supply's pulses, below their peak
  double noise_db;  // above the noise power
};
constexpr std::array<ReceiverDetector, 6> detectors = {
    {{.id = "peak", .label = "Peak", .tag_value = "peak", .pulses_db = 0, .noise_db = 10},
     {.id = "quasi_peak", .label = "Quasi-peak", .tag_value = "quasi_peak", .pulses_db = -6, .noise_db = 6},
     {.id = "cispr_average", .label = "CISPR average", .tag_value = "cispr_average", .pulses_db = -20, .noise_db = -1},
     {.id = "cispr_rms", .label = "CISPR RMS", .tag_value = "cispr_rms", .pulses_db = -15, .noise_db = 0},
     {.id = "average", .label = "Average", .tag_value = "average_voltage", .pulses_db = -22, .noise_db = -1},
     {.id = "rms", .label = "RMS", .tag_value = "rms", .pulses_db = -15, .noise_db = 0}}};

ReceiverDetector const &detector_of(std::string_view id) {
  auto const found = std::ranges::find(std::span{detectors}, id, &ReceiverDetector::id);
  return found == std::span{detectors}.end() ? detectors.front() : *found;
}

std::vector<Choice> detector_choices() {
  return detectors | std::views::transform([](ReceiverDetector const &detector) {
           return Choice{.id = std::string{detector.id}, .label = std::string{detector.label}, .tag_value = std::string{detector.tag_value}};
         }) |
         std::ranges::to<std::vector>();
}

Choice plain(std::string_view id, std::string_view label) { return Choice{.id = std::string{id}, .label = std::string{label}, .tag_value = ""}; }

ScanLimits const &scan_limits() {
  static ScanLimits const limits{
      .frequency = {.min = min_frequency_hz, .max = max_receiver_hz, .step = 0},
      .time = {.min = min_time_s, .max = max_time_s, .step = 0},
      .rbws = {200, 1e3, 9e3, 10e3, 100e3, 120e3, 1e6},
      .max_ranges = 10,
      .attenuation = {plain("auto", "Auto"), plain("0", "0 dB"), plain("10", "10 dB"), plain("20", "20 dB"), plain("30", "30 dB")},
      .preamp = {plain("off", "Off"), plain("on", "On")},
      .input = {}};
  return limits;
}

// Conducted and radiated emission: 150 kHz to 30 MHz and 30 MHz to 1 GHz.
std::vector<ScanRange> start_ranges() {
  // NOLINTBEGIN(readability-magic-numbers): named by their fields
  return {{.start_hz = 150e3, .stop_hz = 30e6, .step_hz = 4e3, .rbw_hz = 9e3, .time_s = 1e-3, .attenuation = "auto", .preamp = "off", .input = ""},
          {.start_hz = 30e6, .stop_hz = 1e9, .step_hz = 40e3, .rbw_hz = 120e3, .time_s = 1e-4, .attenuation = "auto", .preamp = "off", .input = ""}};
  // NOLINTEND(readability-magic-numbers)
}

/** Lines of a multiple of the spacing, seen through the filter; its bandwidth is that at -6 dB. */
double nearest_line_db(double frequency_hz, double spacing_hz, double rbw_hz) {
  double const line = std::max(1.0, std::round(frequency_hz / spacing_hz));
  double const detune = 2 * (frequency_hz - (line * spacing_hz)) / rbw_hz;
  constexpr double edge_db = 6.02;
  return -edge_db * detune * detune;
}

/** dBm of a switching supply's pulses, a clock's harmonics and the receiver's noise. */
double emission_dbm(double frequency_hz, ScanRange const &with, ReceiverDetector const &detector) {
  constexpr double supply_hz = 130e3;
  constexpr double clock_hz = 25e6;
  double const supply_order = std::max(1.0, frequency_hz / supply_hz);
  double const supply_dbm = -32 - (25 * std::log10(supply_order)) + nearest_line_db(frequency_hz, supply_hz, with.rbw_hz) + detector.pulses_db;
  double const clock_order = std::max(1.0, std::round(frequency_hz / clock_hz));
  double const clock_dbm =
      -58 - (8 * std::log10(clock_order)) + (8 * std::sin(1.7 * clock_order)) + nearest_line_db(frequency_hz, clock_hz, with.rbw_hz);
  double const attenuation_db = with.attenuation == "auto" ? 10 : std::stod(with.attenuation);
  double const noise_figure_db = (with.preamp == "on" ? 6 : 14) + attenuation_db;
  double const noise_dbm = -174 + (10 * std::log10(with.rbw_hz)) + noise_figure_db + detector.noise_db;
  auto const milliwatts = [](double dbm) { return std::pow(10.0, dbm / 10); };
  return 10 * std::log10(milliwatts(supply_dbm) + milliwatts(clock_dbm) + milliwatts(noise_dbm));
}

struct Peak {
  double frequency_hz = 0;
  std::int64_t trace = 1;
  double dbm = 0;
  std::string detector; // of a final measurement
};

struct ReceiverSettings {
  ScanRange receiver{.start_hz = 1e6,
                     .stop_hz = 1e6,
                     .step_hz = 0,
                     .rbw_hz = 9e3,
                     .time_s = 0.1,
                     .attenuation = "auto",
                     .preamp = "off",
                     .input = ""}; // tuned to start_hz
  std::array<std::string, max_detectors> level_detectors = {"peak", "quasi_peak", "cispr_average"};
  std::vector<ScanRange> ranges = start_ranges();
  std::array<std::string, 2> trace_detectors = {"peak", "cispr_average"};
  bool trace2 = true;
  std::string unit = "dBµV";
  double ref_level = 90;
  double display_range_db = 100;
  std::int64_t peaks = 10; // the search looks for
  std::array<std::string, 2> final_detectors = {"quasi_peak", "cispr_average"};
  double final_time_s = 1;
  bool continuous = false;
};

/** `level[2].detector` is 1; nothing for another id. */
std::optional<std::size_t> index_in(std::string_view id, std::string_view name, std::string_view field, std::size_t count) {
  for(auto const index : iota(std::size_t{0}, count)) {
    if(id == std::format("{}[{}]{}", name, index + 1, field)) {
      return index;
    }
  }
  return std::nullopt;
}

// Every method runs on the runner's one thread; it answers during a scan, so it never reports busy.
class SimReceiver final : public Device {
public:
  SimReceiver(Clock const &clock, SimOptions const &options) : clock(clock), options(options), rng(options.seed), opened(clock.now()) {}

  Schema schema() override {
    Schema schema;
    schema.device_label = "Simulated receiver";
    schema.groups = {Group{.id = "receiver", .label = "Receiver", .parent = ""}, Group{.id = "peaks", .label = "Peaks", .parent = ""},
                     Group{.id = "sweep", .label = "Sweep", .parent = ""}, Group{.id = "traces", .label = "Traces", .parent = ""}};
    add_receiver(schema);
    add_scan(schema);
    add_peaks(schema);
    set_defaults(schema.parameters, snapshot_of(ReceiverSettings{}));
    return schema;
  }

  using Device::read;
  Result<Values> read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) override {
    Values all = snapshot();
    if(ids.empty()) {
      return all;
    }
    Values values;
    for(Id const &id : ids) {
      Value const *const value = find_value(all, id);
      if(value == nullptr) {
        return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: not a parameter of the receiver", .id = id});
      }
      values.emplace_back(id, *value);
    }
    return values;
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    Values const before = snapshot();
    WriteReport report;
    for(auto const &[id, value] : changes) {
      report.results.push_back(apply(id, value));
    }
    Values const now = snapshot();
    auto const parameters = schema().parameters;
    bool shapes_changed = now.size() != before.size();
    report.schema_changed = shapes_changed;
    for(auto const &[id, value] : now) {
      Value const *const old_value = find_value(before, id);
      if(old_value == nullptr || !same_value(value, *old_value)) {
        shapes_changed = shapes_changed || find_parameter(parameters, id)->shapes_data;
        report.schema_changed = report.schema_changed || id == "unit.power" || index_in(id, "level", ".detector", max_detectors).has_value();
        report.changed.emplace_back(id, value);
      }
    }
    if(shapes_changed) {
      ++settings_sequence;
      scan.reset();
    }
    report.settings_sequence = settings_sequence;
    return report;
  }

  Result<Values> run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) override {
    if(action == "single_sweep") {
      armed = true;
      scan.reset();
      return Values{};
    }
    if(action == "peak_search") {
      search_peaks();
      lists_changed = true;
      return Values{};
    }
    if(action == "final_measurement") {
      return measure_peaks(progress);
    }
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: no such action", .id = action});
  }

  Result<void> acquire(Sink &sink) override {
    if(std::exchange(lists_changed, false)) {
      sink.changed({{"scan.peaks", peak_table()}, {"scan.final", final_table()}}, settings_sequence);
    }
    for(;;) {
      if(StopReason const stop = sink.stop_requested(); stop != StopReason::none) {
        if(stop == StopReason::close) {
          return std::unexpected(Error{.code = Code::cancelled, .message = "sim: acquire was ended by close", .id = ""});
        }
        return Result<void>{}; // the scan stays pending for the next acquire
      }
      if(!scan.has_value() && (settings.continuous || armed)) {
        armed = false;
        start_scan();
      }
      if(scan.has_value()) {
        show_scan(*scan, sink);
      } else if(clock.now() >= next_reading) {
        next_reading = clock.now() + seconds_duration(std::max(settings.receiver.time_s, min_reading_s));
        sink.frame(reading());
      }
      std::this_thread::sleep_for(wait_slice);
    }
  }

private:
  struct Scan {
    SteadyTime shown;
    std::vector<SteadyTime> ends; // of every point
    std::vector<std::vector<double>> dbm;
    Frame frame;
  };

  void add_receiver(Schema &schema) const {
    auto const add = [&](Parameter parameter, std::string description) {
      parameter.group = "receiver";
      schema.parameters.push_back(described(std::move(parameter), std::move(description)));
    };
    Parameter frequency = param("receiver.frequency", "Frequency", Type::real, "Hz", "receiver.frequency", false);
    frequency.ranges = {scan_limits().frequency};
    add(std::move(frequency), "Where the receiver measures while it does not scan.");
    Parameter rbw = param("receiver.rbw", "RBW", Type::real, "Hz", "", false);
    rbw.allowed = scan_limits().rbws;
    add(std::move(rbw), "Its bandwidth at -6 dB.");
    Parameter time = param("receiver.time", "Measurement time", Type::real, "s", "", false);
    time.ranges = {scan_limits().time};
    add(std::move(time), "The time of one reading.");
    for(auto const index : iota(std::size_t{0}, max_detectors)) {
      Parameter detector =
          param(std::format("level[{}].detector", index + 1), std::format("Detector {}", index + 1), Type::choice, "", "receiver.detector", false);
      detector.choices = detector_choices();
      if(index > 0) {
        detector.choices.insert(detector.choices.begin(), plain("off", "Off"));
      }
      add(std::move(detector), "What a reading holds.");
    }
    Parameter attenuation = param("receiver.attenuation", "Attenuation", Type::choice, "", "", false);
    attenuation.choices = scan_limits().attenuation;
    add(std::move(attenuation), "Input attenuation of the readings.");
    Parameter preamp = param("receiver.preamp", "Preamp", Type::choice, "", "", false);
    preamp.choices = scan_limits().preamp;
    add(std::move(preamp), "The preamplifier of the readings.");
    Stream stream;
    stream.id = "level";
    stream.label = "Receiver";
    stream.kind = StreamKind::reading;
    for(auto const &[index, detector] : enumerate(settings.level_detectors)) {
      if(detector != "off") {
        stream.channels.push_back(std::format("level[{}]", index + 1));
        stream.channel_labels.emplace_back(detector_of(detector).label);
      }
    }
    schema.streams.push_back(std::move(stream));
  }

  void add_scan(Schema &schema) const {
    Parameter ranges = scan_ranges_parameter(scan_limits());
    ranges.group = "sweep";
    schema.parameters.push_back(std::move(ranges));
    Parameter detector = param("detector", "Detector", Type::choice, "", "spectrum.detector", true);
    detector.choices = detector_choices();
    schema.parameters.push_back(detector);
    schema.parameters.push_back(param("trace[2].enabled", "Trace 2", Type::boolean, "", "spectrum.trace_enabled", true));
    if(settings.trace2) {
      detector.id = "trace[2].detector";
      detector.label = "Trace 2 detector";
      schema.parameters.push_back(std::move(detector));
    }
    Parameter unit = param("unit.power", "Unit", Type::choice, "", "spectrum.level_unit", true);
    for(std::string const symbol : {"dBµV", "dBm"}) {
      unit.choices.push_back(Choice{.id = symbol, .label = symbol, .tag_value = symbol});
    }
    schema.parameters.push_back(std::move(unit));
    schema.parameters.push_back(param("ref_level", "Reference level", Type::real, settings.unit, "spectrum.ref_level", false));
    Parameter display = param("display.range", "Display range", Type::real, "dB", "spectrum.display_range", false);
    display.ranges = {{.min = min_display_range_db, .max = max_display_range_db, .step = 0}};
    schema.parameters.push_back(std::move(display));
    schema.parameters.push_back(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous", false));
    Action single;
    single.id = "single_sweep";
    single.label = "Single sweep";
    single.description = "Starts one scan; its frames come from acquire.";
    single.tag = "spectrum.single_sweep";
    schema.actions.push_back(std::move(single));
    Stream stream;
    stream.id = "scan";
    stream.label = "Scan";
    stream.channels = settings.trace2 ? std::vector<Id>{"trace[1]", "trace[2]"} : std::vector<Id>{"trace[1]"};
    schema.streams.insert(schema.streams.begin(), std::move(stream));
  }

  void add_peaks(Schema &schema) const {
    auto const add = [&](Parameter parameter, std::string description) {
      parameter.group = "peaks";
      schema.parameters.push_back(described(std::move(parameter), std::move(description)));
    };
    Parameter count = param("peaks.count", "Peaks", Type::integer, "", "", false);
    count.ranges = {{.min = 1, .max = static_cast<double>(max_peaks), .step = 1}};
    add(std::move(count), "How many peaks a search takes from each trace.");
    Parameter peaks = param("scan.peaks", "Peak list", Type::table, "", "receiver.peaks", false);
    peaks.columns = {"frequency", "trace", "level"};
    peaks.column_labels = {"Frequency", "Trace", "Level"};
    peaks.column_units = {"Hz", "", settings.unit};
    peaks.may_be_empty = true;
    add(std::move(peaks), "The frequencies a final measurement takes.");
    for(auto const trace : iota(std::size_t{0}, settings.trace2 ? std::size_t{2} : std::size_t{1})) {
      Parameter detector = param(std::format("final[{}].detector", trace + 1), std::format("Final detector {}", trace + 1), Type::choice);
      detector.choices = detector_choices();
      add(std::move(detector), "What the final measurement takes the peaks of this trace with.");
    }
    Parameter time = param("final.time", "Final time", Type::real, "s");
    time.ranges = {scan_limits().time};
    add(std::move(time), "The time of a final measurement at each peak.");
    Parameter final = read_only(param("scan.final", "Final results", Type::table, "", "receiver.peaks", false), "The last final measurement.");
    final.columns = {"frequency", "trace", "detector", "level"};
    final.column_labels = {"Frequency", "Trace", "Detector", "Level"};
    final.column_units = {"Hz", "", "", settings.unit};
    final.group = "peaks";
    schema.parameters.push_back(std::move(final));
    Action search;
    search.id = "peak_search";
    search.label = "Search peaks";
    search.description = "Fills the peak list from the last scan.";
    search.group = "peaks";
    schema.actions.push_back(search);
    Action measure;
    measure.id = "final_measurement";
    measure.label = "Final measurement";
    measure.description = "Measures every frequency of the peak list with the final detectors.";
    measure.long_running = true;
    measure.cancellable = true;
    measure.group = "peaks";
    schema.actions.push_back(measure);
  }

  [[nodiscard]] double shown(double dbm) const { return from_dbm(dbm, settings.unit); }

  [[nodiscard]] Table peak_table() const {
    Table table{.columns = {"frequency", "trace", "level"}, .rows = {}};
    for(auto const &peak : peaks) {
      table.rows.push_back({peak.frequency_hz, peak.trace, shown(peak.dbm)});
    }
    return table;
  }

  [[nodiscard]] Table final_table() const {
    Table table{.columns = {"frequency", "trace", "detector", "level"}, .rows = {}};
    for(auto const &peak : finals) {
      table.rows.push_back({peak.frequency_hz, peak.trace, std::string{detector_of(peak.detector).label}, shown(peak.dbm)});
    }
    return table;
  }

  static Values snapshot_of(ReceiverSettings const &from) {
    Values values = {{"receiver.frequency", from.receiver.start_hz},
                     {"receiver.rbw", from.receiver.rbw_hz},
                     {"receiver.time", from.receiver.time_s},
                     {"receiver.attenuation", from.receiver.attenuation},
                     {"receiver.preamp", from.receiver.preamp},
                     {"scan.ranges", to_table(from.ranges, scan_limits())},
                     {"detector", from.trace_detectors[0]},
                     {"trace[2].enabled", from.trace2},
                     {"unit.power", from.unit},
                     {"ref_level", from.ref_level},
                     {"display.range", from.display_range_db},
                     {"continuous", from.continuous},
                     {"peaks.count", from.peaks},
                     {"final[1].detector", from.final_detectors[0]},
                     {"final.time", from.final_time_s}};
    for(auto const &[index, detector] : enumerate(from.level_detectors)) {
      values.emplace_back(std::format("level[{}].detector", index + 1), detector);
    }
    if(from.trace2) {
      values.emplace_back("trace[2].detector", from.trace_detectors[1]);
      values.emplace_back("final[2].detector", from.final_detectors[1]);
    }
    return values;
  }

  [[nodiscard]] Values snapshot() const {
    Values values = snapshot_of(settings);
    values.emplace_back("scan.peaks", peak_table());
    values.emplace_back("scan.final", final_table());
    return values;
  }

  WriteResult apply(Id const &id, Value const &value) {
    auto const result = [&](Outcome outcome, std::string message = {}) {
      Values const now = snapshot();
      Value const *const held = find_value(now, id);
      return WriteResult{.id = id, .outcome = outcome, .value = held == nullptr ? Value{} : *held, .message = std::move(message)};
    };
    auto const parameters = schema().parameters;
    if(auto const reason = check_change(parameters, id, value); reason.has_value()) {
      return result(Outcome::rejected, *reason);
    }
    std::optional<std::string> reason;
    if(auto const *const table = std::get_if<Table>(&value); table != nullptr) {
      reason = id == "scan.ranges" ? take_ranges(*table) : take_peaks(*table);
    } else if(auto const *const text = std::get_if<std::string>(&value); text != nullptr) {
      take_choice(id, *text);
    } else if(auto const *const flag = std::get_if<bool>(&value); flag != nullptr) {
      (id == "continuous" ? settings.continuous : settings.trace2) = *flag;
    } else {
      take_number(id, as_number(value).value_or(0));
    }
    if(reason.has_value()) {
      return result(Outcome::rejected, "sim: " + *reason);
    }
    WriteResult written = result(Outcome::applied);
    if(as_number(written.value) != as_number(value) || (std::holds_alternative<Table>(value) && !same_value(written.value, value))) {
      written.outcome = Outcome::coerced;
    }
    return written;
  }

  std::optional<std::string> take_ranges(Table const &table) {
    auto ranges = scan_ranges_from(table, scan_limits());
    if(!ranges.has_value()) {
      return ranges.error();
    }
    settings.ranges = std::move(*ranges);
    return std::nullopt;
  }

  /** The levels are the scan's: a written one is ignored. */
  std::optional<std::string> take_peaks(Table const &table) {
    auto const frequency = std::ranges::find(table.columns, std::string_view{"frequency"}) - table.columns.begin();
    auto const trace = std::ranges::find(table.columns, std::string_view{"trace"}) - table.columns.begin();
    auto const columns = std::ssize(table.columns);
    if(frequency == columns || table.rows.size() > static_cast<std::size_t>(2 * max_peaks)) {
      return "a peak list has a frequency column and up to 100 rows";
    }
    std::vector<Peak> taken;
    for(auto const &row : table.rows) {
      auto const number = [&row](std::ptrdiff_t place) -> std::optional<double> {
        return place < std::ssize(row) ? std::visit([](auto const &held) { return as_number(Value{held}); }, row[static_cast<std::size_t>(place)])
                                       : std::nullopt;
      };
      auto const hertz = number(frequency);
      if(!hertz.has_value() || !std::isfinite(*hertz)) {
        return "a peak needs a frequency";
      }
      double const kept = std::clamp(*hertz, min_frequency_hz, max_receiver_hz);
      std::int64_t const source = settings.trace2 && number(trace) == 2.0 ? 2 : 1;
      taken.push_back(Peak{.frequency_hz = kept, .trace = source, .dbm = level_of_scan(kept, source), .detector = {}});
    }
    std::ranges::stable_sort(taken, {}, &Peak::frequency_hz);
    peaks = std::move(taken);
    return std::nullopt;
  }

  void take_choice(Id const &id, std::string const &wanted) {
    if(id == "receiver.attenuation") {
      settings.receiver.attenuation = wanted;
    } else if(id == "receiver.preamp") {
      settings.receiver.preamp = wanted;
    } else if(id == "detector") {
      settings.trace_detectors[0] = wanted;
    } else if(id == "trace[2].detector") {
      settings.trace_detectors[1] = wanted;
    } else if(auto const level = index_in(id, "level", ".detector", max_detectors); level.has_value()) {
      settings.level_detectors.at(*level) = wanted;
    } else if(auto const trace = index_in(id, "final", ".detector", 2); trace.has_value()) {
      settings.final_detectors.at(*trace) = wanted;
    } else { // the number of the reference level converts with the unit
      settings.ref_level = from_dbm(to_dbm(settings.unit, settings.ref_level), wanted);
      settings.unit = wanted;
    }
  }

  void take_number(Id const &id, double wanted) {
    auto const &limits = scan_limits();
    if(id == "receiver.frequency") {
      settings.receiver.start_hz = settings.receiver.stop_hz = std::clamp(wanted, limits.frequency.min, limits.frequency.max);
    } else if(id == "receiver.rbw") {
      settings.receiver.rbw_hz = nearest_on_log_scale(wanted, limits.rbws);
    } else if(id == "receiver.time") {
      settings.receiver.time_s = std::clamp(wanted, limits.time.min, limits.time.max);
    } else if(id == "final.time") {
      settings.final_time_s = std::clamp(wanted, limits.time.min, limits.time.max);
    } else if(id == "peaks.count") {
      settings.peaks = static_cast<std::int64_t>(std::clamp(wanted, 1.0, static_cast<double>(max_peaks)));
    } else if(id == "display.range") {
      settings.display_range_db = std::clamp(wanted, min_display_range_db, max_display_range_db);
    } else {
      settings.ref_level = wanted;
    }
  }

  /** The longer the measurement, the steadier the noise. */
  double measured_dbm(double frequency_hz, ScanRange const &with, std::string const &detector) {
    double const sigma_db = 3 / std::sqrt(std::max(1.0, with.time_s * with.rbw_hz));
    return emission_dbm(frequency_hz, with, detector_of(detector)) + std::normal_distribution<double>{0, sigma_db}(rng);
  }

  Frame frame_of(char const *stream) {
    Frame frame;
    frame.stream = stream;
    frame.settings_sequence = settings_sequence;
    frame.time = frame.time_start = std::chrono::system_clock::now();
    for(auto const &parameter : schema().parameters) {
      if(parameter.shapes_data) {
        frame.provenance.emplace_back(parameter.id, *find_value(snapshot(), parameter.id));
      }
    }
    return frame;
  }

  Frame reading() {
    Frame frame = frame_of("level");
    double const now_s = std::chrono::duration<double>(clock.now() - opened).count();
    frame.x = Axis{.points = Grid{.start = now_s, .stop = now_s, .count = 1}, .unit = "s"};
    frame.provenance.emplace_back("receiver.frequency", settings.receiver.start_hz);
    frame.provenance.emplace_back("receiver.rbw", settings.receiver.rbw_hz);
    for(auto const &[index, detector] : enumerate(settings.level_detectors)) {
      if(detector != "off") {
        auto const level = static_cast<float>(shown(measured_dbm(settings.receiver.start_hz, settings.receiver, detector)));
        frame.channels.push_back(Channel{.id = std::format("level[{}]", index + 1), .unit = settings.unit, .data = std::vector<float>{level}});
      }
    }
    return frame;
  }

  void start_scan() {
    std::vector<double> frequencies;
    std::vector<SteadyTime> ends;
    double at_s = 0;
    std::vector<std::vector<float>> traces(settings.trace2 ? 2 : 1);
    std::vector<std::vector<double>> dbm(traces.size());
    auto const start = clock.now();
    for(auto const &range : settings.ranges) {
      for(double const frequency : scan_frequencies(range)) {
        if(!frequencies.empty() && frequency <= frequencies.back()) {
          continue; // two ranges meet
        }
        frequencies.push_back(frequency);
        at_s += range.time_s / options.speed;
        ends.push_back(start + seconds_duration(at_s));
        for(auto const &[index, trace] : enumerate(traces)) {
          auto const slot = static_cast<std::size_t>(index);
          double const level = measured_dbm(frequency, range, settings.trace_detectors.at(slot));
          dbm[slot].push_back(level);
          trace.push_back(static_cast<float>(shown(level)));
        }
      }
    }
    Frame frame = frame_of("scan");
    frame.x = Axis{.points = std::move(frequencies), .unit = "Hz"};
    for(auto const &[index, trace] : enumerate(traces)) {
      frame.channels.push_back(Channel{.id = std::format("trace[{}]", index + 1), .unit = settings.unit, .data = std::move(trace)});
    }
    scan = Scan{.shown = start, .ends = std::move(ends), .dbm = std::move(dbm), .frame = std::move(frame)};
  }

  void show_scan(Scan &running, Sink &sink) {
    auto const now = clock.now();
    if(now >= running.ends.back()) {
      Frame whole = std::move(running.frame);
      held_frequencies = std::get<std::vector<double>>(whole.x.points);
      held_dbm = std::move(running.dbm);
      whole.time = std::chrono::system_clock::now();
      scan.reset();
      next_reading = {};
      sink.frame(std::move(whole));
      return;
    }
    if(now - running.shown < running_interval) {
      return;
    }
    running.shown = now;
    Frame part = running.frame;
    part.complete = false;
    part.swept = static_cast<std::uint32_t>(std::ranges::upper_bound(running.ends, now) - running.ends.begin());
    for(auto &channel : part.channels) {
      std::ranges::fill(std::get<std::vector<float>>(channel.data) | std::views::drop(*part.swept), std::numeric_limits<float>::quiet_NaN());
    }
    double const fraction = static_cast<double>(*part.swept) / static_cast<double>(running.ends.size());
    sink.frame(std::move(part));
    sink.report(fraction, "scan");
  }

  /** What the last scan holds nearest to the frequency; the floor of the receiver's range without one. */
  [[nodiscard]] double level_of_scan(double frequency_hz, std::int64_t trace) const {
    auto const slot = static_cast<std::size_t>(trace - 1);
    if(held_frequencies.empty() || slot >= held_dbm.size()) {
      return floor_dbm;
    }
    auto const nearest = std::ranges::min_element(held_frequencies, {}, [&](double held) { return std::abs(held - frequency_hz); });
    return held_dbm[slot][static_cast<std::size_t>(nearest - held_frequencies.begin())];
  }

  /** The strongest points, none beside a stronger one. */
  void search_peaks() {
    peaks.clear();
    finals.clear();
    for(auto const &[index, levels] : enumerate(held_dbm | std::views::take(settings.trace2 ? 2 : 1))) {
      std::vector<std::size_t> order = iota(std::size_t{0}, levels.size()) | std::ranges::to<std::vector>();
      std::ranges::sort(order, std::greater{}, [&levels](std::size_t point) { return levels[point]; });
      std::vector<Peak> found;
      for(std::size_t const point : order) {
        if(std::ssize(found) >= settings.peaks) {
          break;
        }
        double const frequency = held_frequencies[point];
        bool const beside = std::ranges::any_of(found, [frequency](Peak const &peak) {
          return frequency < peak.frequency_hz * peak_spacing && frequency > peak.frequency_hz / peak_spacing;
        });
        if(!beside) {
          found.push_back(Peak{.frequency_hz = frequency, .trace = index + 1, .dbm = levels[point], .detector = {}});
        }
      }
      peaks.append_range(found);
    }
    std::ranges::stable_sort(peaks, {}, &Peak::frequency_hz);
  }

  Result<Values> measure_peaks(Progress &progress) {
    if(peaks.empty()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "the peak list is empty", .id = "final_measurement"});
    }
    std::vector<Peak> taken;
    for(auto const &peak : peaks) {
      auto const until = clock.now() + seconds_duration(settings.final_time_s / options.speed);
      while(clock.now() < until) {
        if(progress.stop_requested() == StopReason::cancel || progress.stop_requested() == StopReason::close) {
          return std::unexpected(Error{.code = Code::cancelled, .message = "sim: the final measurement was cancelled", .id = "final_measurement"});
        }
        std::this_thread::sleep_for(wait_slice);
      }
      auto const range = std::ranges::find_if(settings.ranges, [&peak](ScanRange const &one) { return peak.frequency_hz <= one.stop_hz; });
      ScanRange with = range == settings.ranges.end() ? settings.ranges.back() : *range;
      with.time_s = settings.final_time_s;
      std::string const &detector = settings.final_detectors.at(static_cast<std::size_t>(peak.trace - 1));
      taken.push_back(
          Peak{.frequency_hz = peak.frequency_hz, .trace = peak.trace, .dbm = measured_dbm(peak.frequency_hz, with, detector), .detector = detector});
      progress.report(static_cast<double>(taken.size()) / static_cast<double>(peaks.size()), "final measurement");
    }
    finals = std::move(taken);
    lists_changed = true;
    return Values{};
  }

  Clock const &clock; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members) the driver's clock outlives the device
  SimOptions options;
  std::mt19937_64 rng;
  SteadyTime opened;
  ReceiverSettings settings;
  std::uint64_t settings_sequence = 1;
  bool armed = false;
  std::optional<Scan> scan; // the running one
  SteadyTime next_reading;
  std::vector<double> held_frequencies; // of the last whole scan
  std::vector<std::vector<double>> held_dbm;
  std::vector<Peak> peaks;
  std::vector<Peak> finals;
  bool lists_changed = false; // by an action; the next acquire tells
};

} // namespace

std::unique_ptr<Device> make_sim_receiver(Clock const &clock, SimOptions const &options) { return std::make_unique<SimReceiver>(clock, options); }

} // namespace rfbench::plugins::sim
