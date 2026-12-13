// The device and the driver seam of the sim plugin (doc/plugins/sim.md): the constructor, Driver::open with the address
// options, and the factory the tests use.

#include "sim_internal.hpp"

#include <algorithm>
#include <charconv>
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
  auto [ptr, ec] = std::from_chars(text.begin(), text.end(), value);
  if (ec == std::errc{} && ptr == text.end()) {
    return value;
  }
  return std::nullopt;
}

std::optional<std::uint64_t> parse_count(std::string_view text) {
  std::uint64_t value = 0;
  auto [ptr, ec] = std::from_chars(text.begin(), text.end(), value);
  if (ec == std::errc{} && ptr == text.end()) {
    return value;
  }
  return std::nullopt;
}

} // namespace

SimDevice::SimDevice(device::Clock const &clock, SimOptions const &options)
  : clock(clock), options(options), rng(static_cast<std::uint64_t>(options.seed)) {
  recompute_derived(); // the auto RBW and sweep time follow the default window (sim.md)
}

std::string_view SimDriver::name() const { return "sim"; }

std::vector<Found> SimDriver::discover(DiscoveryContext const &context) {
  auto in_use = [&](std::string_view locator) {
    return std::ranges::any_of(context.open, [&](auto const &address) {
      auto const parsed = parse_address(address);
      return parsed.has_value() && parsed->plugin == "sim" && parsed->locator == locator;
    });
  };
  return {Found{.address = "sim:analyzer", .label = "Simulated analyzer", .serial = "sim-1", .in_use = in_use("analyzer")},
          Found{.address = "sim:vna", .label = "Simulated network analyzer", .serial = "sim-vna-1", .in_use = in_use("vna")}};
}

Result<std::unique_ptr<Device>>
SimDriver::open(std::string_view address, [[maybe_unused]] Host &host, [[maybe_unused]] Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (parsed->locator != "analyzer" && parsed->locator != "vna") {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown device " + parsed->locator, .id = ""});
  }
  SimOptions options{};
  for (auto const &[key, value] : parsed->options) { // an unknown option is a typo, not something to open a device with
    if (key != "speed" && key != "seed" && key != "disconnect_after" && key != "fail_open" && key != "calibrated") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown option " + key, .id = ""});
    }
    (void)value;
  }
  auto find = [&](std::string_view key) -> std::optional<std::string_view> {
    auto const it = parsed->options.find(std::string{key});
    return it == parsed->options.end() ? std::nullopt : std::optional<std::string_view>{it->second};
  };
  if (auto const value = find("speed"); value.has_value()) {
    auto parsed_value = parse_double(*value);
    if (!parsed_value.has_value() || *parsed_value <= 0) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: speed must be a positive number", .id = ""});
    }
    options.speed = *parsed_value;
  }
  if (auto const value = find("seed"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if (!parsed_value.has_value()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: seed must be a number", .id = ""});
    }
    options.seed = *parsed_value;
  }
  if (auto const value = find("disconnect_after"); value.has_value()) {
    auto parsed_value = parse_count(*value);
    if (!parsed_value.has_value()) {
      return std::unexpected(
          Error{.code = Code::invalid_argument, .message = "sim: disconnect_after must be a number", .id = ""});
    }
    options.disconnect_after = *parsed_value;
  }
  if (auto const value = find("fail_open"); value.has_value()) {
    if (*value == "1") {
      options.fail_open = true;
    } else if (*value != "0") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: fail_open must be 0 or 1", .id = ""});
    }
  }
  if (auto const value = find("calibrated"); value.has_value()) {
    if (*value == "1") {
      options.calibrated = true;
    } else if (*value != "0") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: calibrated must be 0 or 1", .id = ""});
    }
  }
  return parsed->locator == "vna" ? make_sim_vna(clock, options) : make_sim_analyzer(clock, options);
}

std::unique_ptr<Device> make_sim_analyzer(Clock const &clock, SimOptions const &options) {
  return std::make_unique<SimDevice>(clock, options);
}

} // namespace rfbench::plugins::sim
