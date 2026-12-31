// A calibration without hardware; the standards are far enough from ideal that ideal formulas fail.

#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

using Complex = std::complex<double>;

constexpr double table_stop_hz = 6e9;
constexpr std::size_t table_points = 601; // 10 MHz steps

struct Bench {
  std::mutex mutex;
  std::array<std::string, ecal_port_count> switches{"none", "none", "none", "none"};
};

Bench &bench() {
  static Bench state;
  return state;
}

Complex delayed(double size, double delay_s, double frequency_hz) { return std::polar(1.0, -two_pi * frequency_hz * delay_s) * size; }

// NOLINTBEGIN(readability-magic-numbers): sizes and delays of the simulated standards and cables, any values far from ideal
Complex reflection(std::string const &standard, double frequency_hz) {
  if(standard == "open") {
    return delayed(0.97, 40e-12, frequency_hz);
  }
  if(standard == "short") {
    return delayed(-0.93, 30e-12, frequency_hz);
  }
  return delayed(standard == "load" || standard == "none" ? 0.06 : 0.0, 100e-12, frequency_hz);
}

// As the module stores it: port 1 is the lower of its two ports.
std::array<Complex, 4> through(double frequency_hz) {
  Complex const passed = delayed(0.9, 200e-12, frequency_hz);
  return {delayed(0.04, 70e-12, frequency_hz), passed, passed, delayed(-0.07, 90e-12, frequency_hz)};
}

// NOLINTEND(readability-magic-numbers)

class SimEcal final : public Device {
public:
  explicit SimEcal(SimOptions options) : options(std::move(options)) { set_ecal_switches({"none", "none", "none", "none"}); }

  Schema schema() override {
    Schema schema;
    schema.device_label = "Simulated calibration module";
    auto const add = [&schema](Id id, Type type, Access access, std::string tag) {
      Parameter parameter;
      parameter.id = std::move(id);
      parameter.label = parameter.id;
      parameter.type = type;
      parameter.access = access;
      parameter.tag = std::move(tag);
      schema.parameters.push_back(std::move(parameter));
      return &schema.parameters.back();
    };
    for(auto const port : iota(std::size_t{1}, ecal_port_count + 1)) {
      auto *const standard = add("port[" + std::to_string(port) + "].standard", Type::choice, Access::read_write, "ecal.port_standard");
      standard->default_value = Value{std::string{"none"}};
      for(std::string const id : {"none", "open", "short", "load"}) {
        standard->choices.push_back({.id = id, .label = id, .tag_value = ""});
      }
      for(auto const other : iota(std::size_t{1}, ecal_port_count + 1)) {
        if(other != port) {
          for(std::string const kind : {"through", "zero", "line"}) {
            if(kind == "through" || options.line) {
              std::string const id = kind + std::to_string(other);
              standard->choices.push_back({.id = id, .label = id, .tag_value = ""});
            }
          }
        }
      }
    }
    add("temperature.stable", Type::boolean, Access::read, "ecal.stable");
    add("coefficients.set", Type::choice, Access::read_write, "ecal.coefficient_set")->choices = {
        {.id = "FACTORY", .label = "FACTORY", .tag_value = ""}};
    for(auto const &name : table_names()) {
      add("coefficients." + name, Type::table, Access::read, "ecal.coefficients")->columns =
          name.ends_with("through")
              ? std::vector<std::string>{"frequency", "s11_re", "s11_im", "s21_re", "s21_im", "s12_re", "s12_im", "s22_re", "s22_im"}
              : std::vector<std::string>{"frequency", "s11_re", "s11_im"};
    }
    return schema;
  }

  using Device::read;
  Result<Values> read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) override {
    auto const known = schema().parameters;
    std::vector<Id> wanted{ids.begin(), ids.end()};
    bool const everything = wanted.empty();
    if(everything) {
      std::ranges::copy(known | std::views::transform(&Parameter::id), std::back_inserter(wanted));
    }
    Values values;
    for(Id const &id : wanted) {
      if(!std::ranges::contains(known, id, &Parameter::id)) {
        return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown parameter", .id = id});
      }
      // As on a LibreCAL, a read of every value carries no table: a table is read by its id.
      values.emplace_back(id, everything && id.starts_with("coefficients.") && id != "coefficients.set" ? Value{} : value_of(id));
    }
    return values;
  }

  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    if(++writes == options.fail_write) {
      return std::unexpected(Error{.code = Code::io_error, .message = "sim: the module did not answer", .id = ""});
    }
    auto const before = ecal_switches();
    auto switches = before;
    Schema const known = schema();
    WriteReport report;
    report.settings_sequence = 1;
    for(auto const &[id, value] : changes) {
      WriteResult result{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
      if(auto const reason = check_change(known.parameters, id, value); reason.has_value()) {
        result = WriteResult{.id = id,
                             .outcome = Outcome::rejected,
                             .value = std::ranges::contains(known.parameters, id, &Parameter::id) ? value_of(id) : Value{},
                             .message = *reason};
      } else if(std::size_t const port = port_of(id); port != 0) {
        // A through sets both ends; either end leaving it frees the other.
        auto const &wanted = std::get<std::string>(value);
        release(switches, port);
        if(two_ended(wanted)) {
          auto const other = static_cast<std::size_t>(wanted.back() - '0');
          release(switches, other);
          switches.at(other - 1) = wanted.substr(0, wanted.size() - 1) + std::to_string(port);
        }
        switches.at(port - 1) = wanted;
      }
      report.results.push_back(std::move(result));
    }
    set_ecal_switches(switches);
    Values now;
    for(auto const &[id, value] : changes) {
      if(std::ranges::contains(known.parameters, id, &Parameter::id)) {
        now.emplace_back(id, value_of(id));
      }
    }
    settle_results(changes, now, report.results);
    for(auto const index : iota(std::size_t{0}, ecal_port_count)) {
      Id const id = "port[" + std::to_string(index + 1) + "].standard";
      if(switches.at(index) != before.at(index)) {
        report.changed.emplace_back(id, switches.at(index));
      }
    }
    return report;
  }

  Result<Values> run(Id const &action, Values const & /*arguments*/, Progress & /*progress*/) override {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: no such action", .id = action});
  }

  Result<void> acquire([[maybe_unused]] Sink &sink) override { return {}; }

private:
  static std::vector<std::string> table_names() {
    std::vector<std::string> names;
    for(auto const port : iota(std::size_t{1}, ecal_port_count + 1)) {
      for(std::string const standard : {"open", "short", "load"}) {
        names.push_back("p" + std::to_string(port) + "_" + standard);
      }
    }
    for(auto const first : iota(std::size_t{1}, ecal_port_count + 1)) {
      for(auto const second : iota(first + 1, ecal_port_count + 1)) {
        names.push_back("p" + std::to_string(first) + std::to_string(second) + "_through");
      }
    }
    return names;
  }

  static bool two_ended(std::string const &standard) { return standard.back() >= '1' && standard.back() <= '4'; } // names the other port

  /** Opens the port and, of a through, its other end. */
  static void release(std::array<std::string, ecal_port_count> &switches, std::size_t port) {
    auto const held = std::exchange(switches.at(port - 1), "none");
    if(two_ended(held)) {
      switches.at(static_cast<std::size_t>(held.back() - '1')) = "none";
    }
  }

  static std::size_t port_of(Id const &id) {
    for(auto const port : iota(std::size_t{1}, ecal_port_count + 1)) {
      if(id == "port[" + std::to_string(port) + "].standard") {
        return port;
      }
    }
    return 0;
  }

  [[nodiscard]] Value value_of(Id const &id) const {
    if(std::size_t const port = port_of(id); port != 0) {
      return ecal_switches().at(port - 1);
    }
    if(id == "temperature.stable") {
      return !options.unstable;
    }
    if(id == "coefficients.set") {
      return std::string{"FACTORY"};
    }
    Table table;
    bool const two_port = id.ends_with("through");
    std::string const standard = id.substr(id.find('_') + 1);
    for(auto const point : iota(std::size_t{0}, table_points)) {
      double const frequency = table_stop_hz * static_cast<double>(point) / static_cast<double>(table_points - 1);
      std::vector<Scalar> row{Scalar{frequency}};
      auto const put = [&row](Complex const &value) {
        row.emplace_back(value.real());
        row.emplace_back(value.imag());
      };
      if(two_port) {
        std::ranges::for_each(through(frequency), put);
      } else {
        put(reflection(standard, frequency));
      }
      table.rows.push_back(std::move(row));
    }
    return table;
  }

  SimOptions options;
  std::uint64_t writes = 0;
};

} // namespace

std::array<std::string, ecal_port_count> ecal_switches() {
  std::scoped_lock const lock{bench().mutex};
  return bench().switches;
}

void set_ecal_switches(std::array<std::string, ecal_port_count> const &switches) {
  std::scoped_lock const lock{bench().mutex};
  bench().switches = switches;
}

// NOLINTBEGIN(readability-magic-numbers,readability-identifier-length): the simulated cables, and a to d of a 2 x 2 inverse
std::array<Complex, 4> ecal_presents(std::array<std::size_t, 2> const &cabled, std::array<std::string, ecal_port_count> const &switches,
                                     double frequency_hz) {
  bool const any_switched = std::ranges::any_of(cabled, [&](std::size_t port) { return port != 0 && switches.at(port - 1) != "none"; });
  if(!any_switched) {
    return band_pass_s_parameters(frequency_hz);
  }
  auto const at_end = [&](std::size_t port) { return port == 0 ? Complex{0.9} : reflection(switches.at(port - 1), frequency_hz); };
  auto const [first, second] = cabled;
  if(first != 0 && second != 0 && switches.at(first - 1) == "through" + std::to_string(second)) {
    auto const thru = through(frequency_hz);
    return first < second ? thru : std::array{thru[3], thru[2], thru[1], thru[0]};
  }
  for(auto const &[kind, delay_s] : {std::pair{"zero", 0.0}, std::pair{"line", 100e-12}}) {
    if(first != 0 && second != 0 && switches.at(first - 1) == kind + std::to_string(second)) {
      Complex const passed = delayed(1.0, delay_s, frequency_hz);
      return {0.0, passed, passed, 0.0};
    }
  }
  return {at_end(first), 0.0, 0.0, at_end(second)};
}

std::array<Complex, 4> through_error_box(std::array<Complex, 4> const &actual, double frequency_hz) {
  // One two-port per cable: directivity, the match seen from the device and the two transmission paths.
  std::array const directivity{delayed(0.08, 120e-12, frequency_hz), delayed(0.05, 210e-12, frequency_hz)};
  std::array const match{delayed(0.12, 300e-12, frequency_hz), delayed(0.09, 260e-12, frequency_hz)};
  std::array const inward{delayed(0.75, 500e-12, frequency_hz), delayed(0.70, 450e-12, frequency_hz)};
  std::array const outward{delayed(0.80, 520e-12, frequency_hz), delayed(0.65, 430e-12, frequency_hz)};
  auto const &[s11, s21, s12, s22] = actual;
  // M = D + E01 · S · (I − E11·S)⁻¹ · E10
  Complex const a = 1.0 - (match[0] * s11);
  Complex const b = -match[0] * s12;
  Complex const c = -match[1] * s21;
  Complex const d = 1.0 - (match[1] * s22);
  Complex const determinant = (a * d) - (b * c);
  Complex const t11 = ((s11 * d) - (s12 * c)) / determinant;
  Complex const t12 = ((s12 * a) - (s11 * b)) / determinant;
  Complex const t21 = ((s21 * d) - (s22 * c)) / determinant;
  Complex const t22 = ((s22 * a) - (s21 * b)) / determinant;
  return {directivity[0] + (outward[0] * t11 * inward[0]), outward[1] * t21 * inward[0], outward[0] * t12 * inward[1],
          directivity[1] + (outward[1] * t22 * inward[1])};
}

// NOLINTEND(readability-magic-numbers,readability-identifier-length)

std::unique_ptr<Device> make_sim_ecal(SimOptions const &options) { return std::make_unique<SimEcal>(options); }

} // namespace rfbench::plugins::sim
