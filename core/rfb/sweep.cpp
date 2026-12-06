// rfb sweep: one trace of one instrument, as CSV or JSON; rfb watch: a summary line of every trace of a continuous sweep.
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <print>
#include <semaphore>
#include <string>

#include "commands.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"

namespace {

using namespace std::chrono_literals;

constexpr std::chrono::nanoseconds acquire_timeout = 30s;
constexpr std::chrono::milliseconds interrupt_poll = 50ms; // how often watch looks for Ctrl-C
constexpr rfbench::ClientId client = 0;

std::atomic<bool> interrupted = false; // set by SIGINT
static_assert(std::atomic<bool>::is_always_lock_free, "a signal handler may only touch a lock-free atomic");

// What the command line asks for.
struct Request {
  std::string_view command; // "sweep" or "watch"
  std::string_view address;
  std::optional<double> center_hz, span_hz, start_hz, stop_hz, rbw_hz, points, count;
  std::string_view format = "csv";
  std::string_view output;
};

/**
 * Reports a command line error.
 *
 * @param command the command's name
 * @param message what is wrong
 *
 * @return the exit code 2
 */
int usage_error(std::string_view command, std::string_view message) {
  std::println(stderr, "rfb {}: {}", command, message);
  return 2;
}

/**
 * Parses the arguments of the command.
 *
 * @param args the arguments after the command name
 * @param request the request to fill; its command is set
 *
 * @return an error message, or nothing
 */
[[nodiscard]] std::optional<std::string> parse(std::span<std::string_view const> args, Request &request) {
  for(std::size_t i = 0; i < args.size(); ++i) {
    std::string_view const arg = args[i];
    if(!arg.starts_with("--")) {
      if(!request.address.empty()) {
        return "unexpected argument '" + std::string{arg} + "'";
      }
      request.address = arg;
      continue;
    }
    if(i + 1 == args.size()) {
      return std::string{arg} + " needs a value";
    }
    std::string_view const value = args[++i];
    std::optional<double> *number = arg == "--center"   ? &request.center_hz
                                    : arg == "--span"   ? &request.span_hz
                                    : arg == "--start"  ? &request.start_hz
                                    : arg == "--stop"   ? &request.stop_hz
                                    : arg == "--rbw"    ? &request.rbw_hz
                                    : arg == "--points" ? &request.points
                                    : arg == "--count"  ? &request.count
                                                        : nullptr;
    if(number != nullptr) {
      *number = parse_number(value);
      if(!number->has_value()) {
        return "'" + std::string{value} + "' is not a number";
      }
    } else if(arg == "--format" && request.command == "sweep" && (value == "csv" || value == "json")) {
      request.format = value;
    } else if(arg == "--output" && request.command == "sweep") {
      request.output = value;
    } else {
      return "unknown option or value: " + std::string{arg} + " " + std::string{value};
    }
  }
  if(request.address.empty()) {
    return "no address";
  }
  if(request.start_hz.has_value() != request.stop_hz.has_value()) {
    return "--start and --stop go together";
  }
  if(request.start_hz.has_value() && (request.center_hz.has_value() || request.span_hz.has_value())) {
    return "--start and --stop replace --center and --span";
  }
  if(request.points.has_value() && (*request.points < 1 || *request.points > 4e9 || *request.points != std::floor(*request.points))) {
    return "--points must be a positive integer";
  }
  if(request.count.has_value() && request.command != "watch") {
    return "--count is an option of watch";
  }
  if(request.count.has_value() && (*request.count < 1 || *request.count != std::floor(*request.count))) {
    return "--count must be a positive integer";
  }
  return std::nullopt;
}

/**
 * Builds the settings to request: only the groups that the command line names.
 *
 * @param request the command line
 * @param current the instrument's settings now, for the half of a frequency range that is not given
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings make_request(Request const &request, RfbenchSpectrumSettings const &current) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  if(request.start_hz.has_value()) {
    settings.center_hz = (*request.start_hz + *request.stop_hz) / 2;
    settings.span_hz = *request.stop_hz - *request.start_hz;
    settings.fields |= RFBENCH_SPECTRUM_FREQUENCY;
  } else if(request.center_hz.has_value() || request.span_hz.has_value()) {
    settings.center_hz = request.center_hz.value_or(current.center_hz);
    settings.span_hz = request.span_hz.value_or(current.span_hz);
    settings.fields |= RFBENCH_SPECTRUM_FREQUENCY;
  }
  if(request.points.has_value()) {
    settings.points = static_cast<std::uint32_t>(*request.points);
    settings.fields |= RFBENCH_SPECTRUM_POINTS;
  }
  if(request.rbw_hz.has_value()) {
    settings.rbw_hz = *request.rbw_hz;
    settings.rbw_auto = false;
    settings.fields |= RFBENCH_SPECTRUM_RBW;
  }
  return settings;
}

/**
 * Reports a failed call.
 *
 * @param command the command's name
 * @param what the step that failed
 * @param error the error
 *
 * @return the exit code 1
 */
int failed(std::string_view command, std::string_view what, rfbench::Error const &error) {
  std::println(stderr, "rfb {}: {}: {} (status {})", command, what, error.message, static_cast<std::uint32_t>(error.status));
  return 1;
}

/**
 * Makes a request of the control thread and waits for its result.
 *
 * @param request a function that makes the request with the callback it gets
 *
 * @return the result
 */
template <class T, class Request> [[nodiscard]] std::expected<T, rfbench::Error> wait_for(Request &&request) {
  std::promise<std::expected<T, rfbench::Error>> promise;
  auto result = promise.get_future();
  std::forward<Request>(request)([&promise](std::expected<T, rfbench::Error> value) { promise.set_value(std::move(value)); });
  return result.get();
}

/**
 * Opens the instrument and applies the settings that the command line names.
 *
 * @param request the command line
 * @param on_state the listener of the instrument's state, nullptr for none
 *
 * @return the instrument, or the exit code 1 after reporting why it failed
 */
[[nodiscard]] std::expected<std::unique_ptr<rfbench::InstrumentControl>, int>
open_configured(Request const &request, std::move_only_function<void(rfbench::InstrumentState)> on_state = nullptr) {
  auto instrument = rfbench::Instrument::open(request.address);
  if(!instrument.has_value()) {
    return std::unexpected{failed(request.command, "open", instrument.error())};
  }
  auto control = std::make_unique<rfbench::InstrumentControl>(*std::move(instrument), std::move(on_state));
  auto const current = wait_for<RfbenchSpectrumSettings>([&](auto done) { control->settings(client, std::move(done)); });
  if(!current.has_value()) {
    return std::unexpected{failed(request.command, "settings", current.error())};
  }
  auto const applied =
      wait_for<RfbenchSpectrumSettings>([&](auto done) { control->configure(client, make_request(request, *current), std::move(done)); });
  if(!applied.has_value()) {
    return std::unexpected{failed(request.command, "configure", applied.error())};
  }
  return control;
}

/**
 * Describes a trace in one line: when it ended, its settings generation, its points and its highest point.
 *
 * @param trace the trace
 *
 * @return the line
 */
[[nodiscard]] std::string summary(rfbench::Trace const &trace) {
  std::chrono::sys_time<std::chrono::milliseconds> const end{std::chrono::floor<std::chrono::milliseconds>(std::chrono::nanoseconds{trace.end_ns})};
  std::string line = std::format("{:%FT%TZ} generation {} points {}", end, trace.settings_generation, trace.levels.size());
  if(trace.levels.empty()) {
    return line;
  }
  auto const peak = std::ranges::max_element(trace.levels);
  double const fraction =
      trace.levels.size() > 1 ? static_cast<double>(peak - trace.levels.begin()) / static_cast<double>(trace.levels.size() - 1) : 0.0;
  constexpr std::array<char const *, 4> units{"dBm", "dBFS", "dBmV", "dBuV"};
  return line + std::format(" peak {:.6f} MHz {:.1f} {}", (trace.start_hz + fraction * (trace.stop_hz - trace.start_hz)) / 1e6, *peak,
                            trace.unit < units.size() ? units[trace.unit] : "");
}

} // namespace

int sweep_command(std::span<std::string_view const> args) {
  Request request;
  request.command = "sweep";
  if(auto const problem = parse(args, request); problem.has_value()) {
    return usage_error(request.command, *problem);
  }
  auto const control = open_configured(request);
  if(!control.has_value()) {
    return control.error();
  }
  auto const trace =
      wait_for<std::shared_ptr<rfbench::Trace const>>([&](auto done) { (*control)->acquire(client, acquire_timeout, std::move(done)); });
  if(!trace.has_value()) {
    return failed(request.command, "acquire", trace.error());
  }
  auto const description = trace_json(request.address, **trace);
  std::string const text = request.format == "json" ? description.dump() + "\n" : trace_csv(description);
  if(request.output.empty()) {
    std::print("{}", text);
    return 0;
  }
  std::ofstream file{std::string{request.output}};
  if(!(file << text).flush()) {
    std::println(stderr, "rfb sweep: cannot write {}", request.output);
    return 1;
  }
  return 0;
}

int watch_command(std::span<std::string_view const> args) {
  Request request;
  request.command = "watch";
  if(auto const problem = parse(args, request); problem.has_value()) {
    return usage_error(request.command, *problem);
  }
  std::binary_semaphore finished{0};
  std::atomic<bool> disconnected = false;
  auto const control = open_configured(request, [&](rfbench::InstrumentState state) {
    if(state == rfbench::InstrumentState::disconnected) {
      disconnected = true;
      finished.release();
    }
  });
  if(!control.has_value()) {
    return control.error();
  }
  std::signal(SIGINT, [](int) { interrupted = true; });
  double printed = 0; // control thread only
  rfbench::SubscriptionId const subscription = (*control)->subscribe([&](std::shared_ptr<rfbench::Trace const> const &trace) {
    if(request.count.has_value() && printed >= *request.count) {
      return;
    }
    std::println("{}", summary(*trace));
    std::ignore = std::fflush(stdout); // a line per trace also through a pipe; a failed flush shows when the program writes again
    if(++printed == request.count) {
      finished.release();
    }
  });
  while(!interrupted && !finished.try_acquire_for(interrupt_poll)) {
  }
  (*control)->unsubscribe(subscription);
  if(disconnected) {
    std::println(stderr, "rfb watch: {} is disconnected", request.address);
    return 1;
  }
  return 0; // Ctrl-C ends a watch without --count; closing the instrument aborts the scan that runs
}

std::optional<double> parse_number(std::string_view text) {
  double value = 0.0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{} || !std::isfinite(value)) {
    return std::nullopt;
  }
  std::string_view const suffix = text.substr(static_cast<std::size_t>(end - text.data()));
  if(suffix.empty()) {
    return value;
  }
  if(suffix == "k") {
    return value * 1e3;
  }
  if(suffix == "M") {
    return value * 1e6;
  }
  return suffix == "G" ? std::optional{value * 1e9} : std::nullopt;
}
