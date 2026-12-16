// The test-only plugin of the server's event tests (doc/server.md#tests): devices that report open progress, log at
// trace and warning while the open runs, report sweep progress from acquire, run an action long past the watchdog's
// expected end, and fail reads, writes and one action with a device error — so that the server events and error paths
// the sim cannot raise (doc/protocol.md) are reachable offline. The module is built for the tests and stays in their
// directory, never in a plugin directory `rfb` loads.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/plugin.hpp"

namespace {

using rfbench::device::Access;
using rfbench::device::Action;
using rfbench::device::Code;
using rfbench::device::Device;
using rfbench::device::DiscoveryContext;
using rfbench::device::Driver;
using rfbench::device::Error;
using rfbench::device::Found;
using rfbench::device::Host;
using rfbench::device::Id;
using rfbench::device::Level;
using rfbench::device::Outcome;
using rfbench::device::Parameter;
using rfbench::device::Progress;
using rfbench::device::Result;
using rfbench::device::Schema;
using rfbench::device::Sink;
using rfbench::device::StopReason;
using rfbench::device::Type;
using rfbench::device::Values;
using rfbench::device::WriteReport;
using rfbench::device::WriteResult;
using rfbench::device::parse_address;

// How long the "slow" action runs: past the lowered watchdog spans of the event tests, inside their wait limit.
constexpr auto slow_run = std::chrono::milliseconds(1000);

// What discovery lists: the locator, the label and the serial of the id rule's test devices.
struct Listing {
  std::string_view locator;
  std::string_view label;
  std::string_view serial;
};

constexpr std::array<Listing, 6> listings = {
    Listing{.locator = "plain", .label = "Event test plain", .serial = "55030"},
    Listing{.locator = "dirty", .label = "Event test dirty", .serial = "a/b c:d"},
    Listing{.locator = "dup1", .label = "Event test dup one", .serial = "x/y"},
    Listing{.locator = "dup2", .label = "Event test dup two", .serial = "x-y"},
    Listing{.locator = "blank", .label = "Event test blank", .serial = ""},
    Listing{.locator = "drop", .label = "Event test drop", .serial = "7"},
};

// One event-test device: its behavior comes from the schema and the address options of its open.
class TestDevice final : public Device {
public:
  /**
   * @param reports_sweep acquire reports sweep progress until it is stopped
   * @param disconnects acquire fails with `disconnected`
   */
  TestDevice(bool reports_sweep, bool disconnects) : reports_sweep(reports_sweep), disconnects(disconnects) {}

  /**
   * The schema: a `broken` parameter whose read and write fail, a long `slow` action and a failing `fail` action.
   *
   * @return the schema
   */
  [[nodiscard]] Schema schema() override {
    Schema schema;
    schema.device_label = "Event test device";
    Parameter broken;
    broken.id = "broken";
    broken.label = "Broken";
    broken.description = "A read and a write that name it fail with a device error.";
    broken.type = Type::real;
    broken.access = Access::read_write;
    schema.parameters.push_back(std::move(broken));
    Action slow;
    slow.id = "slow";
    slow.label = "Slow";
    slow.description = "Runs a second without a heartbeat, past the watchdog's expected end.";
    slow.long_running = true;
    slow.cancellable = true;
    schema.actions.push_back(std::move(slow));
    Action fail;
    fail.id = "fail";
    fail.label = "Fail";
    fail.description = "Fails with a device error.";
    schema.actions.push_back(std::move(fail));
    return schema;
  }

  /**
   * Fails with a device error when `broken` is among the ids; reads nothing else.
   *
   * @param ids the ids asked for
   * @param progress unused
   *
   * @return no values, or the error
   */
  Result<Values> read(std::span<const Id> ids, [[maybe_unused]] Progress &progress) override {
    for (Id const &id : ids) {
      if (id == "broken") {
        return std::unexpected(Error{.code = Code::device_error, .message = "the device refused the read", .id = "broken"});
      }
    }
    return Values{};
  }

  /**
   * Fails with a device error when `broken` is among the changes; applies every other change.
   *
   * @param changes the requested changes
   * @param progress unused
   *
   * @return the report, or the error
   */
  Result<WriteReport> write(Values const &changes, [[maybe_unused]] Progress &progress) override {
    for (auto const &change : changes) {
      if (change.first == "broken") {
        return std::unexpected(Error{.code = Code::device_error, .message = "the device refused the write", .id = "broken"});
      }
    }
    WriteReport report;
    for (auto const &change : changes) {
      report.results.push_back(
          WriteResult{.id = change.first, .outcome = Outcome::applied, .value = change.second, .message = ""});
      report.changed.push_back(change);
    }
    report.settings_sequence = ++sequence;
    return report;
  }

  /**
   * Runs `fail` (a device error) or `slow` (a second without a heartbeat, stopped early by a stop request).
   *
   * @param action the action id
   * @param arguments unused
   * @param progress tells when to stop
   *
   * @return no values, or the error
   */
  Result<Values> run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) override {
    if (action == "fail") {
      return std::unexpected(Error{.code = Code::device_error, .message = "the action failed", .id = "fail"});
    }
    auto const end = std::chrono::steady_clock::now() + slow_run;
    while (std::chrono::steady_clock::now() < end && progress.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return Values{};
  }

  /**
   * Fails with `disconnected`, reports sweep progress until stopped, or returns at once, by the device's flags.
   *
   * @param sink the frame sink, used for the progress and the stop request
   *
   * @return nothing, or the error
   */
  Result<void> acquire(Sink &sink) override {
    if (disconnects) {
      return std::unexpected(Error{.code = Code::disconnected, .message = "the device went away", .id = ""});
    }
    if (!reports_sweep) {
      return {}; // the runner calls acquire again a second later (§8)
    }
    while (sink.stop_requested() == StopReason::none) {
      sink.report(0.5, "sweeping");
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return {};
  }

private:
  bool reports_sweep;
  bool disconnects; // acquire reports the device gone
  std::uint64_t sequence = 1;
};

/**
 * Turns one 0-or-1 address option into its flag; anything else is an invalid_argument naming the option.
 *
 * @param key the option's name, for the message
 * @param value the option's text
 *
 * @return the flag, or the error
 */
Result<bool> option_flag(std::string const &key, std::string_view value) {
  if (value == "0") {
    return false;
  }
  if (value == "1") {
    return true;
  }
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "evtest: " + key + " must be 0 or 1", .id = ""});
}

// The evtest driver: the devices of the listings, and the open's report and log behaviors as address options.
class TestDriver final : public Driver {
public:
  /**
   * @return the driver's name, `evtest`
   */
  [[nodiscard]] std::string_view name() const override { return "evtest"; }

  /**
   * Lists the devices of the id rule's tests, whatever the context asks.
   *
   * @param context the discovery context; its open addresses set `in_use`
   *
   * @return one entry per listing
   */
  [[nodiscard]] std::vector<Found> discover(DiscoveryContext const &context) override {
    std::vector<Found> found;
    for (auto const &listing : listings) {
      std::string const address = std::string{"evtest:"} + std::string{listing.locator};
      bool const in_use = std::ranges::any_of(context.open, [&](std::string const &open) { return open == address; });
      found.push_back(Found{.address = address, .label = std::string{listing.label}, .serial = std::string{listing.serial},
                            .in_use = in_use});
    }
    return found;
  }

  /**
   * Opens a test device; the address options `opening`, `log` and `progress` (0 or 1) switch the events it raises, and
   * the locator `drop` makes acquire report the device gone.
   *
   * @param address the address
   * @param host receives the logs
   * @param progress receives the open's progress
   *
   * @return the device, or invalid_argument for an unknown option
   */
  [[nodiscard]] Result<std::unique_ptr<Device>> open(std::string_view address, Host &host, Progress &progress) override {
    auto const parsed = parse_address(address);
    if (!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    bool opening = false;
    bool logging = false;
    bool reports_sweep = false;
    for (auto const &[key, value] : parsed->options) {
      bool *target = nullptr;
      if (key == "opening") {
        target = &opening;
      } else if (key == "log") {
        target = &logging;
      } else if (key == "progress") {
        target = &reports_sweep;
      }
      if (target == nullptr) {
        return std::unexpected(
            Error{.code = Code::invalid_argument, .message = "evtest: unknown option " + key, .id = ""});
      }
      auto const flag = option_flag(key, value);
      if (!flag.has_value()) {
        return std::unexpected(flag.error());
      }
      *target = *flag;
    }
    if (opening) {
      progress.report(0.25, "opening");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      progress.report(0.75, "almost open");
    }
    if (logging) {
      host.log(Level::trace, "the traffic stays in the server log");
      host.log(Level::warning, "the device warns while it opens");
    }
    return std::make_unique<TestDevice>(reports_sweep, parsed->locator == "drop");
  }
};

} // namespace

RFBENCH_PLUGIN(TestDriver)