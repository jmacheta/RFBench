#include "sim_internal.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

std::optional<double> parse_double(std::string_view text) {
  double value = 0;
  auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(ec == std::errc{} && ptr == text.data() + text.size()) {
    return value;
  }
  return std::nullopt;
}

std::optional<std::uint64_t> parse_count(std::string_view text) {
  std::uint64_t value = 0;
  auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(ec == std::errc{} && ptr == text.data() + text.size()) {
    return value;
  }
  return std::nullopt;
}

} // namespace

SimDevice::SimDevice(device::Clock const &clock, SimOptions const &options)
    : clock(clock), options(options), rng(static_cast<std::uint64_t>(options.seed)) {
  recompute_derived();
}

std::string_view SimDriver::name() const { return "sim"; }

std::vector<Found> SimDriver::discover(DiscoveryContext const &context) {
  auto in_use = [&](std::string_view locator) {
    return std::ranges::any_of(context.open, [&](auto const &address) {
      auto const parsed = parse_address(address);
      return parsed.has_value() && parsed->plugin == "sim" && parsed->locator == locator;
    });
  };
  std::vector<Found> found{Found{.address = "sim:analyzer", .label = "Simulated analyzer", .serial = "sim-1", .in_use = in_use("analyzer")},
                           Found{.address = "sim:vna", .label = "Simulated network analyzer", .serial = "sim-vna-1", .in_use = in_use("vna")},
                           Found{.address = "sim:receiver", .label = "Simulated receiver", .serial = "sim-receiver-1", .in_use = in_use("receiver")}};
  // The calibration module is listed only where it is asked for.
  if(in_use("ecal") || std::ranges::any_of(context.configured, [](auto const &address) { return address.starts_with("sim:ecal"); })) {
    found.push_back(Found{.address = "sim:ecal",
                          .label = "Simulated calibration module",
                          .serial = "sim-ecal-1",
                          .in_use = in_use("ecal"),
                          .role = "calibration_module"});
  }
  // A configured sim:vna behind the module is that VNA, so it has its serial.
  for(auto const &address : context.configured) {
    if(address.starts_with("sim:vna?") && address.contains("ecal=")) {
      found.push_back(Found{.address = address, .label = "Simulated network analyzer", .serial = "sim-vna-1", .in_use = in_use("vna")});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> SimDriver::open( // NOLINT(readability-function-cognitive-complexity): one check per address option
    std::string_view address, [[maybe_unused]] Host &host, [[maybe_unused]] Progress &progress) {
  auto parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(parsed->locator != "analyzer" && parsed->locator != "vna" && parsed->locator != "receiver" && parsed->locator != "ecal") {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown device " + parsed->locator, .id = ""});
  }
  SimOptions options{};
  for(auto const &[key, value] : parsed->options) { // an unknown option is a typo, not something to open a device with
    if(key != "speed" && key != "seed" && key != "disconnect_after" && key != "reject_write" && key != "fail_open" && key != "calibrated" &&
       key != "ecal" && key != "incomplete" && key != "unstable" && key != "fail_write" && key != "clock_offset" && key != "cable" && key != "line" &&
       key != "rx_channels") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown option " + key, .id = ""});
    }
    (void)value;
  }
  auto find = [&](std::string_view key) -> std::optional<std::string_view> {
    auto const it = parsed->options.find(std::string{key});
    return it == parsed->options.end() ? std::nullopt : std::optional<std::string_view>{it->second};
  };
  if(auto const value = find("speed"); value.has_value()) {
    auto parsed_value = parse_double(*value);
    if(!parsed_value.has_value() || *parsed_value <= 0) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: speed must be a positive number", .id = ""});
    }
    options.speed = *parsed_value;
  }
  if(auto const value = find("seed"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if(!parsed_value.has_value()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: seed must be a number", .id = ""});
    }
    options.seed = *parsed_value;
  }
  if(auto const value = find("disconnect_after"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if(!parsed_value.has_value()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: disconnect_after must be a number", .id = ""});
    }
    options.disconnect_after = *parsed_value;
  }
  if(auto const value = find("fail_open"); value.has_value()) {
    if(*value == "1") {
      options.fail_open = true;
    } else if(*value != "0") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: fail_open must be 0 or 1", .id = ""});
    }
  }
  if(auto const value = find("calibrated"); value.has_value()) {
    if(*value == "1") {
      options.calibrated = true;
    } else if(*value != "0") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: calibrated must be 0 or 1", .id = ""});
    }
  }
  if(auto const value = find("ecal"); value.has_value()) {
    if(value->size() != 2 || !std::ranges::all_of(*value, [](char digit) { return digit >= '0' && digit <= '4'; })) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: ecal is two port digits", .id = ""});
    }
    options.ecal = *value;
  }
  if(auto const value = find("clock_offset"); value.has_value()) {
    auto parsed_value = parse_double(*value);
    if(!parsed_value.has_value() || !(std::abs(*parsed_value) <= 1e9)) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: clock_offset must be a number of seconds", .id = ""});
    }
    options.clock_offset_s = *parsed_value;
  }
  options.cable = find("cable") == "1";
  options.line = find("line") == "1";
  if(auto const value = find("rx_channels"); value.has_value()) {
    if(*value != "1" && *value != "2") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: rx_channels must be 1 or 2", .id = ""});
    }
    options.two_receivers = *value == "2";
  }
  options.incomplete = find("incomplete") == "1";
  options.unstable = find("unstable") == "1";
  if(auto const value = find("fail_write"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if(!parsed_value.has_value()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: fail_write must be a number", .id = ""});
    }
    options.fail_write = *parsed_value;
  }
  if(auto const value = find("reject_write"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if(!parsed_value.has_value()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: reject_write must be a number", .id = ""});
    }
    options.reject_write = *parsed_value;
  }
  if(parsed->locator == "ecal") {
    return make_sim_ecal(options);
  }
  if(parsed->locator == "receiver") {
    return make_sim_receiver(clock, options);
  }
  return parsed->locator == "vna" ? make_sim_vna(clock, options) : make_sim_analyzer(clock, options);
}

std::unique_ptr<Device> make_sim_analyzer(Clock const &clock, SimOptions const &options) { return std::make_unique<SimDevice>(clock, options); }

} // namespace rfbench::plugins::sim
