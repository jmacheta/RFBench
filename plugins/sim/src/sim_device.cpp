#include "sim_internal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

template <class Number> std::optional<Number> whole_number(std::string_view text) {
  Number value{};
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  return error == std::errc{} && end == text.data() + text.size() ? std::optional{value} : std::nullopt;
}

bool take_flag(std::string_view text, bool &out) {
  out = text == "1";
  return out || text == "0";
}

bool take_count(std::string_view text, std::uint64_t &out) {
  auto const value = whole_number<std::uint64_t>(text);
  out = value.value_or(out);
  return value.has_value();
}

bool take_real(std::string_view text, std::pair<double, double> range, double &out) {
  auto const value = whole_number<double>(text);
  bool const taken = value.has_value() && *value >= range.first && *value <= range.second; // false for NaN
  out = taken ? *value : out;
  return taken;
}

constexpr std::pair speed_range{1e-3, 1e9};
constexpr std::pair clock_offset_range{-1e9, 1e9};

struct Option {
  std::string_view key;
  std::string_view devices; // locators
  std::string_view wants;
  bool (*take)(std::string_view text, SimOptions &options);
};

constexpr std::string_view flag_text = "0 or 1";
constexpr std::string_view count_text = "a whole number";

constexpr std::array options_known{
    Option{.key = "speed",
           .devices = "analyzer vna receiver",
           .wants = "a number from 0.001 to 1e9",
           .take = [](auto text, auto &out) { return take_real(text, speed_range, out.speed); }},
    Option{.key = "seed",
           .devices = "analyzer vna receiver",
           .wants = count_text,
           .take = [](auto text, auto &out) { return take_count(text, out.seed); }},
    Option{.key = "disconnect_after",
           .devices = "analyzer vna",
           .wants = count_text,
           .take = [](auto text, auto &out) { return take_count(text, out.disconnect_after); }},
    Option{
        .key = "fail_open", .devices = "analyzer", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.fail_open); }},
    Option{.key = "reject_write",
           .devices = "analyzer",
           .wants = count_text,
           .take = [](auto text, auto &out) { return take_count(text, out.reject_write); }},
    Option{.key = "cable", .devices = "analyzer", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.cable); }},
    Option{.key = "rx_channels",
           .devices = "analyzer",
           .wants = "1 or 2",
           .take =
               [](auto text, auto &out) {
                 out.two_receivers = text == "2";
                 return out.two_receivers || text == "1";
               }},
    Option{.key = "calibrated", .devices = "vna", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.calibrated); }},
    Option{.key = "ecal",
           .devices = "vna",
           .wants = "two port digits",
           .take =
               [](auto text, auto &out) {
                 out.ecal = text;
                 return text.size() == 2 && text.find_first_not_of("01234") == std::string_view::npos;
               }},
    Option{.key = "incomplete", .devices = "vna", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.incomplete); }},
    Option{.key = "clock_offset",
           .devices = "vna",
           .wants = "a number of seconds",
           .take = [](auto text, auto &out) { return take_real(text, clock_offset_range, out.clock_offset_s); }},
    Option{.key = "unstable", .devices = "ecal", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.unstable); }},
    Option{
        .key = "fail_write", .devices = "ecal", .wants = count_text, .take = [](auto text, auto &out) { return take_count(text, out.fail_write); }},
    Option{.key = "line", .devices = "ecal", .wants = flag_text, .take = [](auto text, auto &out) { return take_flag(text, out.line); }},
};

Error invalid(std::string const &message) { return Error{.code = Code::invalid_argument, .message = "sim: " + message, .id = ""}; }

Result<SimOptions> options_of(Address const &address) {
  std::span<Option const> const known{options_known}; // MSVC's array iterators are no pointers
  SimOptions out;
  for(auto const &[key, text] : address.options) { // an unknown option is a typo, not something to open a device with
    auto const option = std::ranges::find(known, key, &Option::key);
    if(option == known.end() || !option->devices.contains(address.locator)) {
      return std::unexpected(invalid(address.locator + " has no option " + key));
    }
    if(!option->take(text, out)) {
      return std::unexpected(invalid(key + " must be " + std::string{option->wants}));
    }
  }
  return out;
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

Result<std::unique_ptr<Device>> SimDriver::open(std::string_view address, Host & /*host*/, Progress & /*progress*/) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(parsed->locator != "analyzer" && parsed->locator != "vna" && parsed->locator != "receiver" && parsed->locator != "ecal") {
    return std::unexpected(invalid("unknown device " + parsed->locator));
  }
  auto const read = options_of(*parsed);
  if(!read.has_value()) {
    return std::unexpected(read.error());
  }
  SimOptions const &options = *read;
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
