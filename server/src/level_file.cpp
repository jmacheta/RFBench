// The files of the level calibrations: their JSON, the CSV table of an import and the server's copies per serial.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iterator>
#include <ranges>
#include <system_error>

#include "level_internal.hpp"

namespace rfbench::server {
namespace {

constexpr std::string_view level_format = "rfbench-level-calibration";
constexpr std::size_t max_name = 64;
constexpr std::size_t max_points = 4096;

std::optional<std::string> check(measure::LevelCurve const &curve) {
  if(curve.points.size() < 2 || curve.points.size() > max_points) {
    return "a curve holds 2-4096 points";
  }
  double last = 0;
  for(auto const &point : curve.points) {
    if(!std::isfinite(point.k_db) || !std::isfinite(point.hz) || point.hz <= last) {
      return "the points are not ascending frequencies above 0 with a number each";
    }
    last = point.hz;
  }
  for(auto const &table : curve.gains) {
    if(table.steps.empty() || !std::ranges::is_sorted(table.steps, {}, [](auto const &step) { return step.first; })) {
      return "the gain steps of " + table.element + " are not ascending";
    }
  }
  return std::nullopt;
}

std::filesystem::path file_of(std::string const &key, std::string const &name) { return level_directory(key) / (name + ".json"); }

std::optional<double> number_of_text(std::string_view text) {
  while(!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while(!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
    text.remove_suffix(1);
  }
  double value = 0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

} // namespace

std::filesystem::path level_directory(std::string const &key) {
  std::string name;
  for(char const byte : key) {
    bool const plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-';
    name += plain ? byte : '_';
  }
  return user_data_directory("level_calibration") / name;
}

bool valid_level_name(std::string const &name) {
  return !name.empty() && name.size() <= max_name && name.front() != '.' && std::ranges::all_of(name, [](char byte) {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
           std::string_view{" _.-"}.find(byte) != std::string_view::npos;
  });
}

nlohmann::json level_json(measure::LevelCalibration const &calibration) {
  nlohmann::json curves = nlohmann::json::array();
  for(auto const &curve : calibration.curves) {
    nlohmann::json points = nlohmann::json::array();
    for(auto const &point : curve.points) {
      points.push_back({{"hz", point.hz}, {"k_db", point.k_db}, {"flags", point.flags}});
    }
    nlohmann::json gains = nlohmann::json::array();
    for(auto const &table : curve.gains) {
      gains.push_back({{"element", table.element}, {"hz", table.hz}, {"steps", table.steps}});
    }
    curves.push_back({{"receiver", curve.receiver},
                      {"antenna", curve.antenna},
                      {"reference", curve.reference},
                      {"points", std::move(points)},
                      {"gains", std::move(gains)}});
  }
  return {{"format", level_format},     {"version", 1}, {"name", calibration.name}, {"time", calibration.time}, {"source", calibration.source},
          {"curves", std::move(curves)}};
}

std::expected<measure::LevelCalibration, std::string> parse_level(std::string const &text) {
  auto const json = nlohmann::json::parse(text, nullptr, false);
  if(!json.is_object() || json.value("format", nlohmann::json()) != nlohmann::json(level_format) || json.value("version", nlohmann::json()) != 1) {
    return std::unexpected("the file is not a level calibration");
  }
  measure::LevelCalibration out;
  // nlohmann reports a missing or mistyped member by throwing
  try {
    out.name = json.at("name").get<std::string>();
    out.time = json.at("time").get<std::string>();
    out.source = json.at("source").get<std::string>();
    for(auto const &item : json.at("curves")) {
      measure::LevelCurve curve;
      curve.receiver = item.at("receiver").get<std::string>();
      curve.antenna = item.at("antenna").get<std::string>();
      curve.reference = item.at("reference").get<std::map<std::string, double>>();
      for(auto const &point : item.at("points")) {
        curve.points.push_back(
            {.hz = point.at("hz").get<double>(), .k_db = point.at("k_db").get<double>(), .flags = point.at("flags").get<std::vector<std::string>>()});
      }
      for(auto const &table : item.at("gains")) {
        curve.gains.push_back({.element = table.at("element").get<std::string>(),
                               .hz = table.at("hz").get<double>(),
                               .steps = table.at("steps").get<std::vector<std::pair<double, double>>>()});
      }
      if(auto const problem = check(curve); problem.has_value()) {
        return std::unexpected("the file is damaged: " + *problem);
      }
      out.curves.push_back(std::move(curve));
    }
  } catch(nlohmann::json::exception const &error) {
    return std::unexpected(std::string{"the file is damaged: "} + error.what());
  }
  if(out.curves.empty()) {
    return std::unexpected("the file is damaged: it has no curve");
  }
  return out;
}

std::expected<std::vector<measure::LevelPoint>, std::string> parse_level_csv(std::string const &text) {
  std::vector<measure::LevelPoint> out;
  for(auto const part : std::views::split(text, '\n')) {
    std::string_view const row{part};
    auto const comma = row.find(',');
    auto const freq_hz = number_of_text(row.substr(0, comma));
    if(!freq_hz.has_value()) {
      if(out.empty()) {
        continue; // the header
      }
      if(row.find_first_not_of(" \t\r") == std::string_view::npos) {
        continue;
      }
      return std::unexpected("a CSV row is not Hz,dB");
    }
    auto const gain_db = comma == std::string_view::npos ? std::nullopt : number_of_text(row.substr(comma + 1));
    if(!gain_db.has_value()) {
      return std::unexpected("a CSV row is not Hz,dB");
    }
    out.push_back({.hz = *freq_hz, .k_db = *gain_db, .flags = {}});
  }
  std::ranges::sort(out, {}, &measure::LevelPoint::hz);
  if(auto const problem = check({.receiver = "", .antenna = "", .reference = {}, .points = out, .gains = {}}); problem.has_value()) {
    return std::unexpected("the CSV table: " + *problem);
  }
  return out;
}

std::expected<measure::LevelCalibration, std::string> read_level(std::string const &key, std::string const &name) {
  std::error_code missing;
  auto const size = std::filesystem::file_size(file_of(key, name), missing);
  if(!valid_level_name(name) || missing) {
    return std::unexpected("there is no level calibration " + name);
  }
  if(size > max_file_bytes) {
    return std::unexpected("the calibration file is too large");
  }
  std::ifstream file{file_of(key, name), std::ios::binary};
  std::string const text{std::istreambuf_iterator<char>{file}, {}};
  auto out = parse_level(text);
  if(out.has_value()) {
    out->name = name; // the file's name counts
  }
  return out;
}

std::expected<void, std::string> write_level(std::string const &key, measure::LevelCalibration const &calibration) {
  std::error_code ignored;
  std::filesystem::create_directories(level_directory(key), ignored);
  std::ofstream file{file_of(key, calibration.name), std::ios::binary | std::ios::trunc};
  file << level_json(calibration).dump();
  if(!file.flush()) {
    return std::unexpected("the calibration could not be written to " + file_of(key, calibration.name).string());
  }
  return {};
}

void remember_level(std::string const &key, std::string const &name) {
  std::error_code ignored;
  if(name.empty()) {
    std::filesystem::remove(level_directory(key) / "last", ignored);
    return;
  }
  std::filesystem::create_directories(level_directory(key), ignored);
  std::ofstream{level_directory(key) / "last", std::ios::binary | std::ios::trunc} << name;
}

std::string last_level(std::string const &key) {
  std::ifstream file{level_directory(key) / "last", std::ios::binary};
  std::string name;
  std::getline(file, name);
  return name;
}

nlohmann::json level_summary(measure::LevelCalibration const &calibration) {
  nlohmann::json curves = nlohmann::json::array();
  for(auto const &curve : calibration.curves) {
    std::vector<double> usable;
    for(auto const &point : curve.points) {
      if(point.flags.empty()) {
        usable.push_back(point.hz);
      }
    }
    curves.push_back({{"receiver", curve.receiver},
                      {"antenna", curve.antenna},
                      {"start_hz", usable.empty() ? 0 : usable.front()},
                      {"stop_hz", usable.empty() ? 0 : usable.back()},
                      {"points", curve.points.size()},
                      {"flagged", std::ranges::count_if(curve.points, [](auto const &point) { return !point.flags.empty(); })}});
  }
  return {{"name", calibration.name}, {"time", calibration.time}, {"source", calibration.source}, {"curves", std::move(curves)}};
}

} // namespace rfbench::server
