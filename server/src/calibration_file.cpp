// The views of a VNA and a calibration module by their parameters' tags, the label of an active calibration and the
// calibration file.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <ranges>
#include <utility>
#include <variant>

#include "calibration_internal.hpp"

#include "rfbench/device/helpers.hpp"

namespace rfbench::server {

std::unexpected<Error> failed(Code code, std::string message) {
  return std::unexpected(Error{.code = code, .message = std::move(message), .id = ""});
}

std::optional<double> number_in(Values const &values, std::string_view id) {
  Value const *const value = device::find_value(values, id);
  return value == nullptr ? std::nullopt : device::as_number(*value);
}

// The `vna.parameters` choice that measures every S_ji of the given ports, or null.
device::Choice const *choice_with(device::Parameter const &select, std::vector<unsigned> const &ports) {
  auto const found = std::ranges::find_if(select.choices, [&](device::Choice const &choice) {
    auto const listed = tag_values(choice.tag_value);
    return std::ranges::all_of(ports, [&](unsigned receiving) {
      return std::ranges::all_of(ports, [&](unsigned driven) { return std::ranges::contains(listed, std::format("s{}{}", receiving, driven)); });
    });
  });
  return found == select.choices.end() ? nullptr : &*found;
}

// The VNA's ports: the highest N whose S_11..S_NN a `vna.parameters` choice measures.
unsigned port_count(device::Parameter const &select) {
  unsigned count = 0;
  while(count < max_calibration_ports && choice_with(select, {count + 1}) != nullptr) {
    ++count;
  }
  return count;
}

// --- the label and the file ----------------------------------------------------------------------------------------

namespace {

std::string frequency_text(double hertz) {
  for(auto const &[scale, unit] : {std::pair{1e9, "GHz"}, std::pair{1e6, "MHz"}, std::pair{1e3, "kHz"}}) {
    if(hertz >= scale) {
      return std::format("{:.6g} {}", hertz / scale, unit);
    }
  }
  return std::format("{:.6g} Hz", hertz);
}

} // namespace

// `SOLT 1,2 · 100 kHz–6 GHz`, with a note when the stimulus level is not the calibration's.
std::string label_of(ActiveCalibration const &calibration, std::optional<double> level_dbm) {
  auto const &ports = calibration.correction.ports();
  std::string out = ports.size() == 1 ? "SOL " : "SOLT ";
  for(auto [index, port] : enumerate(ports)) {
    out += (index == 0 ? "" : ",") + std::to_string(port);
  }
  out += " · " + frequency_text(calibration.correction.start_hz()) + "–" + frequency_text(calibration.correction.stop_hz());
  if(level_dbm.has_value() && std::abs(*level_dbm - calibration.level_dbm) > level_tolerance_db) {
    out += std::format(" · level differs from {:g} dBm", calibration.level_dbm);
  }
  return out;
}

namespace {

nlohmann::json complex_json(std::vector<Complex> const &values) {
  nlohmann::json out = nlohmann::json::array();
  for(Complex const &value : values) {
    out.push_back(value.real());
    out.push_back(value.imag());
  }
  return out;
}

nlohmann::json coefficient_json(measure::Coefficient const &coefficient) {
  return {{"frequencies", coefficient.frequencies_hz}, {"values", complex_json(coefficient.values)}};
}

} // namespace

nlohmann::json input_json(measure::CalibrationInput const &input) {
  nlohmann::json ports = nlohmann::json::array();
  for(auto const &port : input.ports) {
    ports.push_back({{"vna_port", port.vna_port},
                     {"ecal_port", port.ecal_port},
                     {"open", coefficient_json(port.open)},
                     {"short", coefficient_json(port.shorted)},
                     {"load", coefficient_json(port.load)},
                     {"raw_open", complex_json(port.raw_open)},
                     {"raw_short", complex_json(port.raw_short)},
                     {"raw_load", complex_json(port.raw_load)}});
  }
  nlohmann::json throughs = nlohmann::json::array();
  for(auto const &thru : input.throughs) {
    throughs.push_back({{"first", thru.first},
                        {"second", thru.second},
                        {"through", coefficient_json(thru.through)},
                        {"raw_s11", complex_json(thru.raw_s11)},
                        {"raw_s21", complex_json(thru.raw_s21)},
                        {"raw_s12", complex_json(thru.raw_s12)},
                        {"raw_s22", complex_json(thru.raw_s22)}});
  }
  return {{"frequencies", input.frequencies_hz}, {"ports", std::move(ports)}, {"throughs", std::move(throughs)}};
}

namespace {

// The readers of a file: false for a missing member or one of another shape.
bool read_reals(nlohmann::json const &from, char const *key, std::vector<double> &out) {
  auto const found = from.find(key);
  if(found == from.end() || !found->is_array()) {
    return false;
  }
  out.reserve(found->size());
  for(auto const &item : *found) {
    if(!item.is_number()) {
      return false;
    }
    out.push_back(item.get<double>());
    if(!std::isfinite(out.back())) {
      return false;
    }
  }
  return true;
}

bool read_complex(nlohmann::json const &from, char const *key, std::vector<Complex> &out) {
  std::vector<double> reals;
  if(!read_reals(from, key, reals) || reals.size() % 2 != 0) {
    return false;
  }
  for(std::size_t index = 0; index < reals.size(); index += 2) {
    out.emplace_back(reals[index], reals[index + 1]);
  }
  return true;
}

bool read_coefficient(nlohmann::json const &from, char const *key, measure::Coefficient &out) {
  auto const found = from.find(key);
  return found != from.end() && found->is_object() && read_reals(*found, "frequencies", out.frequencies_hz) &&
         read_complex(*found, "values", out.values);
}

bool read_port_number(nlohmann::json const &from, char const *key, unsigned &out) {
  auto const found = from.find(key);
  if(found == from.end() || !found->is_number_unsigned()) {
    return false;
  }
  auto const value = found->get<std::uint64_t>();
  out = static_cast<unsigned>(value);
  return value >= 1 && value <= max_calibration_ports;
}

} // namespace

std::optional<measure::CalibrationInput> read_input(nlohmann::json const &from) {
  measure::CalibrationInput input;
  auto const ports = from.find("ports");
  auto const throughs = from.find("throughs");
  if(!read_reals(from, "frequencies", input.frequencies_hz) || ports == from.end() || !ports->is_array() || ports->size() > max_calibration_ports ||
     throughs == from.end() || !throughs->is_array() || throughs->size() > max_calibration_ports * max_calibration_ports) {
    return std::nullopt;
  }
  for(auto const &item : *ports) {
    measure::PortStandards port;
    if(!item.is_object() || !read_port_number(item, "vna_port", port.vna_port) || !read_port_number(item, "ecal_port", port.ecal_port) ||
       !read_coefficient(item, "open", port.open) || !read_coefficient(item, "short", port.shorted) || !read_coefficient(item, "load", port.load) ||
       !read_complex(item, "raw_open", port.raw_open) || !read_complex(item, "raw_short", port.raw_short) ||
       !read_complex(item, "raw_load", port.raw_load)) {
      return std::nullopt;
    }
    input.ports.push_back(std::move(port));
  }
  for(auto const &item : *throughs) {
    measure::ThroughStandard thru;
    if(!item.is_object() || !read_port_number(item, "first", thru.first) || !read_port_number(item, "second", thru.second) ||
       !read_coefficient(item, "through", thru.through) || !read_complex(item, "raw_s11", thru.raw_s11) ||
       !read_complex(item, "raw_s21", thru.raw_s21) || !read_complex(item, "raw_s12", thru.raw_s12) || !read_complex(item, "raw_s22", thru.raw_s22)) {
      return std::nullopt;
    }
    input.throughs.push_back(std::move(thru));
  }
  return input;
}

std::expected<std::unique_ptr<ActiveCalibration>, std::string> make_calibration(measure::CalibrationInput const &input, double level_dbm,
                                                                                nlohmann::json const &about) {
  auto correction = measure::Calibration::solve(input);
  if(!correction) {
    return std::unexpected(correction.error());
  }
  nlohmann::json file = input_json(input);
  file.update(about);
  file.update(
      {{"format", file_format}, {"version", 1}, {"level_dbm", level_dbm}, {"time", device::format_iso_utc(std::chrono::system_clock::now())}});
  return std::make_unique<ActiveCalibration>(ActiveCalibration{.correction = std::move(*correction), .level_dbm = level_dbm, .file = file.dump()});
}

std::optional<std::string> unseen_port(measure::CalibrationInput const &input) {
  for(auto const &port : input.ports) {
    if(std::ranges::equal(port.raw_open, port.raw_short,
                          [](Complex const &open, Complex const &shorted) { return std::abs(open - shorted) < standards_seen; })) {
      return std::format("VNA port {} does not see its standards: open and short read the same", port.vna_port);
    }
  }
  return std::nullopt;
}

std::filesystem::path saved_path(std::string const &serial) {
  std::string name;
  for(char const byte : serial) {
    bool const plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-';
    name += plain ? byte : '_';
  }
  return user_data_directory("calibration") / (name + ".json");
}

std::vector<Complex> channel_of(device::Frame const &frame, unsigned receiving, unsigned driven) {
  std::string const id = std::format("s{}{}", receiving, driven);
  auto const found = std::ranges::find(frame.channels, id, &device::Channel::id);
  if(found == frame.channels.end()) {
    return {};
  }
  auto const *const data = std::get_if<std::vector<std::complex<float>>>(&found->data);
  return data == nullptr ? std::vector<Complex>{} : std::vector<Complex>{data->begin(), data->end()};
}

std::vector<double> frequencies_of(device::Frame const &frame, std::size_t points) {
  if(auto const *list = std::get_if<std::vector<double>>(&frame.x.points); list != nullptr) {
    return *list;
  }
  auto const &grid = std::get<device::Grid>(frame.x.points);
  std::vector<double> out(points);
  double const step = points > 1 ? (grid.stop - grid.start) / static_cast<double>(points - 1) : 0;
  for(auto index : iota(std::size_t{0}, points)) {
    out[index] = grid.start + (step * static_cast<double>(index));
  }
  return out;
}

} // namespace rfbench::server
