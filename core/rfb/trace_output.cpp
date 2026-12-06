// The text forms of a trace: the JSON object and the CSV that is made from it.
#include <cmath>
#include <format>
#include <limits>
#include <ranges>
#include <string>

#include "commands.hpp"
#include "rfbench/api_json.hpp"

using nlohmann::ordered_json;

nlohmann::ordered_json trace_json(std::string_view address, rfbench::Trace const &trace) {
  ordered_json out;
  out["address"] = address;
  out["applied"] = rfbench::applied_json(trace.applied);
  out["settings_generation"] = trace.settings_generation;
  out["unit"] = rfbench::name(trace.unit);
  out["calibration"] = rfbench::name(trace.calibration);
  if(!std::isnan(trace.level_accuracy_db)) {
    out["level_accuracy_db"] = trace.level_accuracy_db;
  }
  out["flags"] = rfbench::flags_json(trace.flags);
  out["time_source"] = rfbench::name(trace.time_source);
  out["start_ns"] = std::to_string(trace.start_ns); // decimal strings: JSON numbers are exact only up to 2^53
  out["end_ns"] = std::to_string(trace.end_ns);
  std::size_t const count = trace.levels.size();
  ordered_json frequencies = ordered_json::array();
  for(std::size_t point = 0; point < count; ++point) {
    double const fraction = count > 1 ? static_cast<double>(point) / static_cast<double>(count - 1) : 0.0;
    frequencies.push_back(trace.start_hz + fraction * (trace.stop_hz - trace.start_hz));
  }
  out["frequency_hz"] = std::move(frequencies);
  out["levels"] = trace.levels;
  return out;
}

std::string trace_csv(nlohmann::ordered_json const &description) {
  std::string text;
  auto line = [&](std::string const &key, ordered_json const &value) {
    text += std::format("# {}={}\n", key, value.is_string() ? value.get<std::string>() : value.dump());
  };
  for(auto const &[key, value] : description.items()) {
    if(key == "frequency_hz" || key == "levels") {
      continue;
    }
    if(key == "applied") {
      for(auto const &[name, setting] : value.items()) {
        line(name, setting);
      }
    } else if(key == "flags") {
      text += "# flags=";
      for(auto const &[index, flag] : value.items()) {
        text += (index == "0" ? "" : ",") + flag.get<std::string>();
      }
      text += "\n";
    } else {
      line(key, value);
    }
  }
  text += "frequency_hz,level\n";
  auto const &frequencies = description["frequency_hz"];
  auto const &levels = description["levels"];
  for(std::size_t point = 0; point < frequencies.size(); ++point) {
    text += std::format("{},{}\n", frequencies[point].dump(),
                        levels[point].is_null() ? std::numeric_limits<float>::quiet_NaN() : levels[point].get<float>());
  }
  return text;
}
