// The test-only module of the process host: a device that hangs, aborts or lingers where its address says so.
// hostile:x?hang=open|write|acquire|close, ?abort=acquire|schema (the one after a write), ?linger=<file> (the session of a closed device ends 4 s
// later, then the file is written), ?fail=open (after that session began), ?wait=pause, ?mark=1 (the open writes "opened" into the data
// directory), ?big=run|frame (the result, or the first frame, is beyond the message limit), ?throw=json (run lets a json exception out); the
// configured address hostile:discover hangs the discovery.

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "rfbench/device/plugin.hpp"

namespace {

using namespace rfbench::device;

[[noreturn]] void hang() {
  while(true) {
    std::this_thread::sleep_for(std::chrono::hours{1});
  }
}

std::atomic<int> sessions_ending = 0; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the detached threads outlive every device

class Hostile final : public Device {
public:
  Hostile(Address address, Host &host) : address(std::move(address)), host(host) {}
  Hostile(Hostile const &) = delete;
  Hostile &operator=(Hostile const &) = delete;
  Hostile(Hostile &&) = delete;
  Hostile &operator=(Hostile &&) = delete;

  ~Hostile() override {
    if(option("hang") == "close") {
      hang();
    }
    if(auto const file = option("linger"); !file.empty()) {
      ++sessions_ending;
      std::thread([file] {
        std::this_thread::sleep_for(std::chrono::seconds{4});
        std::ofstream{file} << "done"; // NOLINT(cert-err33-c): the test sees whether the file is there
        --sessions_ending;
      }).detach();
    }
  }

  // NOLINTBEGIN(clang-diagnostic-missing-designated-field-initializers): the other fields are their defaults
  Schema schema() override {
    if(option("abort") == "schema" && extended) {
      std::abort();
    }
    Schema schema;
    schema.device_label = "Hostile";
    schema.parameters = {{.id = "level", .label = "Level", .type = Type::real}, {.id = "points", .label = "Points", .type = Type::real_array}};
    if(extended) {
      schema.parameters.push_back({.id = "extra", .label = "Extra", .type = Type::real});
    }
    schema.actions = {{.id = "count", .label = "Count", .results = {{.id = "steps", .type = Type::real_array}}}};
    schema.streams = {{.id = "trace", .label = "Trace", .channels = {"a"}}};
    return schema;
  }
  // NOLINTEND(clang-diagnostic-missing-designated-field-initializers)

  using Device::read;
  Result<Values> read(std::span<Id const> /*ids*/, Progress &progress) override {
    progress.busy_until(std::chrono::steady_clock::now() + std::chrono::seconds{1}, "reading");
    progress.not_busy();
    host.log(Level::info, "read");
    Values values{{"level", level}, {"points", std::vector<double>{1.0, 2.0}}};
    if(extended) {
      values.emplace_back("extra", std::numeric_limits<double>::infinity());
    }
    return values;
  }

  Result<WriteReport> write(Values const &changes, Progress & /*progress*/) override {
    if(option("hang") == "write") {
      std::ignore = std::signal(SIGTERM, SIG_IGN); // as a vendor library may
      hang();
    }
    WriteReport report;
    report.settings_sequence = ++sequence;
    for(auto const &[id, value] : changes) {
      level = std::get<double>(value); // a number that crossed as an integer would throw here
      report.results.push_back({.id = id, .outcome = Outcome::coerced, .value = value, .message = "as asked"});
      report.changed.emplace_back(id, value);
    }
    report.schema_changed = !extended;
    extended = true;
    return report;
  }

  Result<Values> run(Id const &action, Values const & /*arguments*/, Progress &progress) override {
    if(action != "count") {
      return std::unexpected(Error{.code = Code::unsupported, .message = "no such action", .id = action});
    }
    if(option("throw") == "json") {
      std::ignore = nlohmann::json::parse("{"); // as a plugin that reads a broken file does
    }
    if(option("big") == "run") {
      return Values{{"steps", std::string(std::size_t{65} << 20U, 'x')}};
    }
    progress.report(0.5, "half");
    if(progress.stop_requested() == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "cancelled", .id = action});
    }
    return Values{{"steps", std::vector<double>{3.0}}};
  }

  Result<void> acquire(Sink &sink) override {
    if(option("hang") == "acquire") {
      hang();
    }
    if(option("abort") == "acquire") {
      std::abort();
    }
    if(option("wait") == "pause") { // the level says which stop this call saw
      sink.changed({{"level", static_cast<double>(sink.stop_requested())}}, ++sequence);
      return {};
    }
    sink.changed({{"level", ++level}}, ++sequence);
    bool too_big = option("big") == "frame";
    while(sink.stop_requested() == StopReason::none) {
      Frame frame;
      frame.stream = "trace";
      frame.settings_sequence = sequence;
      frame.time_start = frame.time = std::chrono::system_clock::now();
      std::size_t const points = std::exchange(too_big, false) ? std::size_t{17} << 20U : 2; // 4 bytes each
      frame.x = {.points = Grid{.start = 0, .stop = 1, .count = static_cast<std::uint32_t>(points)}, .unit = "Hz"};
      frame.channels = {{.id = "a", .unit = "dBm", .data = std::vector<float>(points, 1.0F)}};
      sink.frame(std::move(frame));
      std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return {};
  }

private:
  [[nodiscard]] std::string option(std::string const &key) const {
    auto const found = address.options.find(key);
    return found == address.options.end() ? std::string{} : found->second;
  }

  Address address;
  Host &host;
  double level = 1;
  std::uint64_t sequence = 1;
  bool extended = false;
};

class HostileDriver final : public Driver {
public:
  [[nodiscard]] std::string_view name() const override { return "hostile"; }

  [[nodiscard]] std::vector<Found> discover(DiscoveryContext const &context) override {
    for(auto const &address : context.configured) {
      if(address == "hostile:discover") {
        hang();
      }
    }
    return {{.address = "hostile:x", .label = "Hostile", .serial = "H1"}};
  }

  [[nodiscard]] Result<std::unique_ptr<Device>> open(std::string_view address, Host &host, Progress &progress) override {
    auto parsed = parse_address(address);
    if(!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    if(parsed->options["hang"] == "open") {
      hang();
    }
    progress.report(0.25, "opening");
    host.log(Level::warning, "opened");
    if(parsed->options["mark"] == "1") {
      std::ofstream{host.data_directory() / "opened"} << "done"; // NOLINT(cert-err33-c): the test looks for it
    }
    bool const fails = parsed->options["fail"] == "open";
    auto device = std::make_unique<Hostile>(std::move(*parsed), host);
    if(fails) {
      return std::unexpected(Error{.code = Code::device_error, .message = "no answer after the connect", .id = ""});
    }
    return device;
  }

  [[nodiscard]] bool wait_until_released(std::chrono::milliseconds timeout) override {
    auto const end = std::chrono::steady_clock::now() + timeout;
    while(sessions_ending != 0 && std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return sessions_ending == 0;
  }
};

} // namespace

RFBENCH_PLUGIN(HostileDriver)
