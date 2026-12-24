// The user's mechanical calibration kits: one file in the data directory holds them all, each as the protocol gives it,
// with the units printed on kits and Touchstone standards as their file's text.

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "calibration_internal.hpp"

#include "rfbench/measure/deembed.hpp"

namespace rfbench::server {
namespace {

using nlohmann::json;

constexpr std::size_t max_name = 100;
constexpr double pico = 1e-12;

std::filesystem::path kits_path() { return user_data_directory("calibration_kits") / "kits.json"; }

// The number fields of a standard by their names, and what one unit of each is in SI.
std::expected<void, std::string> read_field(measure::KitStandard &out, std::string_view standard, std::string const &key, double value) {
  constexpr std::array<std::pair<std::string_view, double>, 4> capacitance{{{"c0", 1e-15}, {"c1", 1e-27}, {"c2", 1e-36}, {"c3", 1e-45}}};
  constexpr std::array<std::pair<std::string_view, double>, 4> inductance{{{"l0", 1e-12}, {"l1", 1e-24}, {"l2", 1e-33}, {"l3", 1e-42}}};
  auto const coefficient = [&](auto const &names, std::size_t count) {
    for(auto const index : iota(std::size_t{0}, count)) {
      if(key == names[index].first) {
        out.polynomial[index] = value * names[index].second;
        return true;
      }
    }
    return false;
  };
  if(key == "delay_ps" && value >= 0) {
    out.delay_s = value * pico;
  } else if(key == "loss_gohm_s" && value >= 0) {
    out.loss_ohm_s = value * 1e9;
  } else if(key == "z0_ohm" && value > 0) {
    out.z0_ohm = value;
  } else if(key == "r_ohm" && standard == "load" && value >= 0) {
    out.resistance_ohm = value;
  } else if(!(standard == "open" && coefficient(capacitance, 4)) && !(standard == "short" && coefficient(inductance, 4)) &&
            !(standard == "load" && coefficient(inductance, 1))) {
    return std::unexpected(std::string{standard} + ": " + key + " is unknown or out of range");
  }
  return {};
}

std::expected<measure::KitStandard, std::string> standard_of(json const &kit, char const *standard) {
  measure::KitStandard out;
  auto const found = kit.find(standard);
  if(found == kit.end()) {
    return out; // ideal
  }
  std::string const name = standard;
  if(!found->is_object()) {
    return std::unexpected(name + " is not an object");
  }
  if(auto const text = found->find("touchstone"); text != found->end()) {
    if(!text->is_string() || found->size() != 1) {
      return std::unexpected(name + ": a Touchstone standard is its file's text alone");
    }
    unsigned const ports = name == "through" ? 2 : 1;
    auto const points = measure::parse_touchstone(text->get_ref<std::string const &>(), ports);
    if(!points.has_value()) {
      return std::unexpected(std::format("{}: {}", name, points.error()));
    }
    measure::Coefficient table;
    for(auto const &point : *points) {
      table.frequencies_hz.push_back(point.f);
      table.values.insert(table.values.end(), point.s.begin(), point.s.begin() + (ports == 1 ? 1 : 4));
    }
    out.measured = std::move(table);
    return out;
  }
  for(auto const &[key, value] : found->items()) {
    if(!value.is_number() || !std::isfinite(value.get<double>())) {
      return std::unexpected(std::format("{}: {} is not a number", name, key));
    }
    if(auto const read = read_field(out, name, key, value.get<double>()); !read.has_value()) {
      return std::unexpected(read.error());
    }
  }
  return out;
}

// The kit a JSON object describes, or what is wrong with it.
std::expected<measure::Kit, std::string> kit_of(json const &from) {
  if(!from.is_object()) {
    return std::unexpected("a kit is an object");
  }
  auto const name = from.find("name");
  if(name == from.end() || !name->is_string() || name->get_ref<std::string const &>().empty() ||
     name->get_ref<std::string const &>().size() > max_name) {
    return std::unexpected("a kit has a name of at most 100 characters");
  }
  measure::Kit kit;
  for(auto const &[slot, key] :
      {std::pair{&kit.open, "open"}, std::pair{&kit.shorted, "short"}, std::pair{&kit.load, "load"}, std::pair{&kit.through, "through"}}) {
    auto standard = standard_of(from, key);
    if(!standard.has_value()) {
      return std::unexpected(standard.error());
    }
    *slot = std::move(*standard);
  }
  return kit;
}

// The kits of the file; none without one, a refusal for a file that is not one.
std::expected<json, Refusal> read_kits() {
  std::error_code missing;
  if(!std::filesystem::exists(kits_path(), missing)) {
    return json::array();
  }
  std::ifstream file{kits_path(), std::ios::binary};
  json held = json::parse(std::string{std::istreambuf_iterator<char>{file}, {}}, nullptr, false);
  if(!held.is_array()) {
    return refused("io_error", "the kits file is damaged: " + kits_path().string());
  }
  return held;
}

// Written beside and renamed over, so that a failed write loses no kit.
Answer write_kits(json const &kits) {
  auto const path = kits_path();
  auto beside = path;
  beside += ".tmp";
  std::error_code failed;
  {
    std::ofstream file{beside, std::ios::binary | std::ios::trunc};
    file << kits.dump();
    if(!file.flush()) {
      return refused("io_error", "the kits could not be written to " + beside.string());
    }
  }
  std::filesystem::rename(beside, path, failed);
  if(failed) {
    return refused("io_error", "the kits could not be written to " + path.string() + ": " + failed.message());
  }
  return json::object();
}

auto named(json &kits, std::string const &name) {
  return std::ranges::find_if(kits, [&](json const &kit) { return kit.is_object() && kit.value("name", json()) == json(name); });
}

} // namespace

std::expected<measure::Kit, Refusal> stored_kit(std::string const &name) {
  if(name.empty()) {
    return measure::Kit{};
  }
  auto kits = read_kits();
  if(!kits.has_value()) {
    return std::unexpected(kits.error());
  }
  auto const found = named(*kits, name);
  if(found == kits->end()) {
    return refused("bad_request", "there is no kit " + name);
  }
  auto kit = kit_of(*found);
  if(!kit.has_value()) {
    return refused("bad_request", kit.error());
  }
  return *kit;
}

Answer kit_request(std::string const &method, json const &params) {
  auto kits = read_kits();
  if(!kits.has_value()) {
    return std::unexpected(kits.error());
  }
  if(method == "calibration.kit.list") {
    return json{{"kits", std::move(*kits)}};
  }
  if(method == "calibration.kit.delete") {
    auto const name = params.find("name");
    if(name == params.end() || !name->is_string()) {
      return refused("bad_request", "there is no name");
    }
    auto const found = named(*kits, name->get<std::string>());
    if(found == kits->end()) {
      return refused("bad_request", "there is no kit " + name->get<std::string>());
    }
    kits->erase(found);
    return write_kits(*kits);
  }
  auto const kit = params.find("kit");
  if(kit == params.end()) {
    return refused("bad_request", "there is no kit");
  }
  if(auto const read = kit_of(*kit); !read.has_value()) {
    return refused("bad_request", read.error());
  }
  if(auto const found = named(*kits, kit->at("name").get<std::string>()); found != kits->end()) {
    *found = *kit;
  } else {
    kits->push_back(*kit);
  }
  return write_kits(*kits);
}

} // namespace rfbench::server
