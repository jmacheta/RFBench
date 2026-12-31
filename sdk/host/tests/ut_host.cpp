#include <algorithm>
#include <bit>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "messages.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/host/hosted.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/transport/process.hpp"

namespace {

using namespace rfbench;
using namespace std::chrono_literals;
using nlohmann::json;
using std::chrono::steady_clock;

// NOLINTBEGIN(cert-err58-cpp): a test binary that cannot build a path has nothing to do
std::filesystem::path const program{RFBENCH_UT_HOST_PROGRAM};
std::filesystem::path const hostile_module{RFBENCH_UT_MODULE_HOSTILE};
// NOLINTEND(cert-err58-cpp)

// Over the sim and the hostile module, both hosted.
class Server {
public:
  explicit Server(std::vector<std::string> configured = {}, std::map<std::string, bool> overrides = {{"sim", true}})
      : manager(std::make_unique<server::DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_UT_HOST_PLUGINS}, std::move(configured),
                                                        device::WatchdogTiming{.heartbeat_span = 200ms, .unresponsive_after = 100ms},
                                                        server::PluginHosting{.program = program, .overrides = std::move(overrides)})),
        client(manager->connect()), queue(manager->queue(client)) {
    std::ignore = call("hello", {{"protocol", 2}});
  }

  // Earlier messages are dropped.
  template <class Wanted> std::optional<json> next(Wanted wanted, std::chrono::milliseconds limit = 10s) {
    auto const end = steady_clock::now() + limit;
    while(steady_clock::now() < end) {
      auto const message = queue->pop(20ms);
      if(message.has_value() && std::holds_alternative<json>(*message)) {
        if(wanted(std::get<json>(*message))) {
          return std::optional<json>{std::in_place, std::get<json>(*message)};
        }
      } else if(message.has_value()) {
        ++frames;
      }
    }
    return std::nullopt;
  }

  void send(std::string const &method, json params) {
    manager->request(client, {{"id", ++last_id}, {"method", method}, {"params", std::move(params)}});
  }

  json call(std::string const &method, json params, std::chrono::milliseconds limit = 10s) {
    send(method, std::move(params));
    auto const answer = next([this](json const &message) { return message.contains("id") && message["id"] == last_id; }, limit);
    return answer.value_or(json{{"error", {{"code", "no answer"}}}});
  }

  std::optional<json> event(std::string const &name, std::string const &device, std::chrono::milliseconds limit = 10s) {
    return next([&](json const &message) { return message.value("event", "") == name && message["params"].value("device", "") == device; }, limit);
  }

  std::string open(std::string const &address) {
    auto const answer = call("device.open", {{"address", address}});
    EXPECT_TRUE(answer.contains("result")) << answer;
    auto const id = answer.contains("result") ? answer["result"]["device"].get<std::string>() : std::string{};
    return id;
  }

  // The events of a device go to its watchers.
  void watch(std::string const &device) { EXPECT_TRUE(call("device.watch", {{"device", device}}).contains("result")); }

  bool streams(std::string const &device, std::string const &stream) {
    EXPECT_TRUE(call("device.watch", {{"device", device}, {"streams", {{stream, "all"}}}}).contains("result"));
    auto const before = frames;
    auto const end = steady_clock::now() + 10s;
    while(frames == before && steady_clock::now() < end) {
      std::ignore = next([](json const &) { return true; }, 20ms);
    }
    return frames != before;
  }

  std::unique_ptr<server::DeviceManager> manager;
  server::ClientId client;
  std::shared_ptr<server::SendQueue> queue;
  int last_id = 0;
  int frames = 0;
};

#ifndef _WIN32
// Not yet reaped, from every thread's list.
std::set<pid_t> children() {
  std::set<pid_t> found;
  for(auto const &task : std::filesystem::directory_iterator{"/proc/self/task"}) {
    std::ifstream list{task.path() / "children"};
    for(pid_t pid = 0; list >> pid;) {
      found.insert(pid);
    }
  }
  return found;
}

std::size_t descriptors() { return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator{"/proc/self/fd"}, {})); }

bool gone(pid_t pid, std::chrono::milliseconds limit) {
  auto const end = steady_clock::now() + limit;
  // a zombie of another parent counts as gone
  while(steady_clock::now() < end) {
    std::ifstream stat{"/proc/" + std::to_string(pid) + "/stat"};
    std::string line;
    if(!std::getline(stat, line) || line.find(") Z") != std::string::npos) {
      return true;
    }
    std::this_thread::sleep_for(10ms);
  }
  return false;
}

// a macro, so that a failure names the line that asked
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define EXPECT_NO_CHILDREN() EXPECT_TRUE(children().empty()) << "a host process was left"
#else
#define EXPECT_NO_CHILDREN()
#endif

class Listener final : public device::Host, public device::Sink {
public:
  void log(device::Level level, std::string message) override { logs.push_back(std::to_string(static_cast<int>(level)) + " " + message); }
  [[nodiscard]] std::filesystem::path data_directory() const override { return directory; }
  void report(double fraction, std::string_view note) override { reports.push_back(std::format("{} {}", note, fraction)); }
  void busy_until(steady_clock::time_point end, std::string_view note) override {
    busy.emplace_back(note);
    busy_left = end - steady_clock::now();
  }
  void not_busy() override { busy.emplace_back(""); }
  [[nodiscard]] device::StopReason stop_requested() const override { return frames.size() >= stop_after ? device::StopReason::pause : stop; }
  void frame(device::Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(device::Values values, std::uint64_t sequence) override {
    changes = std::move(values);
    change_sequence = sequence;
    if(idle_after_change) { // the last watcher leaves while the plugin's result is on its way
      stop = device::StopReason::idle;
    }
  }
  void schema_changed() override {}

  std::vector<std::string> logs, reports, busy;
  steady_clock::duration busy_left{};
  std::vector<device::Frame> frames;
  device::Values changes;
  std::uint64_t change_sequence = 0;
  std::size_t stop_after = 3;
  device::StopReason stop = device::StopReason::none;
  bool idle_after_change = false;
  std::filesystem::path directory = std::filesystem::temp_directory_path();
};

host::HostedDriver hostile() { return {"hostile", hostile_module, program}; }

TEST(Host, EverythingThePluginSaysReachesTheCaller) {
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  EXPECT_EQ(listener.reports, std::vector<std::string>{"opening 0.25"});
  EXPECT_EQ(listener.logs, std::vector<std::string>{"3 opened"});
  EXPECT_EQ((*device)->schema().parameters.size(), 2U);

  auto const values = (*device)->read({}, listener);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(listener.busy, (std::vector<std::string>{"reading", ""}));
  EXPECT_GT(listener.busy_left, 0ms);
  EXPECT_LE(listener.busy_left, 1s);
  EXPECT_EQ(std::get<std::vector<double>>(values->at(1).second), (std::vector<double>{1.0, 2.0}));

  auto const report = (*device)->write({{"level", 5.0}}, listener);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(report->settings_sequence, 2U);
  EXPECT_EQ(report->results.at(0).outcome, device::Outcome::coerced);
  EXPECT_EQ(report->results.at(0).message, "as asked");
  EXPECT_EQ(std::get<double>(report->results.at(0).value), 5.0);
  // the new parameter's type comes with the new schema: infinity crosses as a string and must come back a number
  auto const after = (*device)->read({}, listener);
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(std::holds_alternative<double>(after->at(0).second));

  auto const run = (*device)->run("count", {}, listener);
  ASSERT_TRUE(run.has_value()) << run.error().message;
  EXPECT_EQ(std::get<std::vector<double>>(run->at(0).second), std::vector<double>{3.0});
  auto const refused = (*device)->run("nothing", {}, listener);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, device::Code::unsupported);
  EXPECT_EQ(refused.error().id, "nothing");

  ASSERT_TRUE((*device)->acquire(listener).has_value());
  EXPECT_GE(listener.frames.size(), 3U);
  EXPECT_EQ(listener.frames.front().channels.at(0).unit, "dBm");
  EXPECT_EQ(listener.change_sequence, 3U);
  EXPECT_EQ(std::get<double>(listener.changes.at(0).second), 6.0);
}

TEST(Host, AModuleThatIsNotTheNamedPluginIsRefused) {
  Listener listener;
  host::HostedDriver named{"other", hostile_module, program};
  auto const wrong = named.open("other:x", listener, listener);
  ASSERT_FALSE(wrong.has_value());
  EXPECT_EQ(wrong.error().code, device::Code::unsupported);
  EXPECT_NE(wrong.error().message.find("is the plugin hostile"), std::string::npos) << wrong.error().message;
  host::HostedDriver text{"hostile", __FILE__, program};
  auto const broken = text.open("hostile:x", listener, listener);
  ASSERT_FALSE(broken.has_value());
  EXPECT_EQ(broken.error().code, device::Code::unsupported) << broken.error().message;
  host::HostedDriver absent{"hostile", hostile_module, program.parent_path() / "no-such-host"};
  auto const unstarted = absent.open("hostile:x", listener, listener);
  ASSERT_FALSE(unstarted.has_value());
  EXPECT_EQ(unstarted.error().code, device::Code::io_error);
  EXPECT_NO_CHILDREN();
}

std::filesystem::path fresh_file() {
  return std::filesystem::temp_directory_path() / ("rfbench_linger_" + std::to_string(steady_clock::now().time_since_epoch().count()));
}

// A vendor's disconnect on a thread of its own takes seconds.
TEST(Host, ASessionThatTakesSecondsToEndEndsBeforeTheHostDoes) {
  auto const file = fresh_file();
  Listener listener;
  auto driver = hostile();
  {
    auto device = driver.open("hostile:x?linger=" + file.string(), listener, listener);
    ASSERT_TRUE(device.has_value()) << device.error().message;
  }
  EXPECT_TRUE(std::filesystem::exists(file));
  std::filesystem::remove(file);
}

TEST(Host, AnOpenThatFailedPastTheConnectAnswersAfterTheSessionEnded) {
  auto const file = fresh_file();
  Listener listener;
  auto driver = hostile();
  auto const device = driver.open("hostile:x?fail=open&linger=" + file.string(), listener, listener);
  ASSERT_FALSE(device.has_value());
  EXPECT_EQ(device.error().code, device::Code::device_error) << device.error().message;
  EXPECT_TRUE(std::filesystem::exists(file));
  std::filesystem::remove(file);
  EXPECT_NO_CHILDREN();
}

TEST(Host, ASlowCloseLeavesOtherDevicesUsableAndAReopenWaitsForIt) {
  auto const file = fresh_file();
  Server server;
  auto const address = "hostile:x?linger=" + file.string();
  auto const device = server.open(address);
  auto const other = server.open("sim:analyzer");
  server.watch(device);
  EXPECT_TRUE(server.call("device.close", {{"device", device}}).contains("result"));
  EXPECT_TRUE(server.streams(other, "spectrum"));
  EXPECT_FALSE(std::filesystem::exists(file)); // the close still runs
  auto const reopened = server.call("device.open", {{"address", address}});
  EXPECT_TRUE(reopened.contains("result")) << reopened;
  EXPECT_TRUE(std::filesystem::exists(file)); // and the open ran after it
  server.manager.reset();
  std::filesystem::remove(file);
}

TEST(Host, APluginThatReturnedOnPauseSeesTheIdleThatCameMeanwhile) {
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x?wait=pause", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  std::ignore = (*device)->schema();
  listener.stop = device::StopReason::pause;
  listener.idle_after_change = true;
  ASSERT_TRUE((*device)->acquire(listener).has_value());
  ASSERT_EQ(listener.changes.size(), 1U);
  EXPECT_EQ(std::get<double>(listener.changes.at(0).second), static_cast<double>(device::StopReason::idle));
}

TEST(Host, APluginAndItsDataDirectoryMayLieBehindNamesOutsideAscii) {
  auto const directory = fresh_file() += u8"_\u0141\u00f3d\u017a-\u03a9"; // Lodz with its Polish letters, and an omega
  std::filesystem::create_directories(directory);
  auto const module = directory / hostile_module.filename();
  std::filesystem::copy_file(hostile_module, module);
  Listener listener;
  listener.directory = directory;
  {
    host::HostedDriver driver{"hostile", module, program};
    auto const device = driver.open("hostile:x?mark=1", listener, listener);
    ASSERT_TRUE(device.has_value()) << device.error().message;
  }
  EXPECT_TRUE(std::filesystem::exists(directory / "opened"));
  std::filesystem::remove_all(directory);
}

TEST(HostMessages, EveryPairReadsWhatItWrote) {
  device::DiscoveryContext context;
  context.serial_ports = {{.path = "/dev/x", .usb = {.vendor_id = 1, .product_id = 2, .serial = "s", .product = "p", .manufacturer = "m"}}};
  context.usb = {{.vendor_id = 3, .product_id = 4, .serial = "t", .product = "q", .manufacturer = "n"}};
  context.configured = {"a:b"};
  context.open = {"c:d"};
  context.deadline = steady_clock::now() + 1s;
  json const written = host::context_to_json(context);
  json again = host::context_to_json(host::context_from_json(written));
  again["ms"] = written["ms"];
  EXPECT_EQ(again, written);

  std::vector<device::Found> const found{{.address = "a:b", .label = "l", .serial = "s", .in_use = true, .role = "r"}};
  EXPECT_EQ(host::found_to_json(host::found_from_json(host::found_to_json(found))), host::found_to_json(found));

  device::WriteReport report;
  report.results = {{.id = "level", .outcome = device::Outcome::coerced, .value = 2.0, .message = "why"}};
  report.changed = {{"level", 2.0}};
  report.settings_sequence = 7;
  report.schema_changed = true;
  std::vector<device::Parameter> const types{device::param("level", "Level", device::Type::real)};
  bool asked_after_a_change = false;
  auto const read = host::report_from_json(host::report_to_json(report), [&](bool schema_changed) {
    asked_after_a_change = schema_changed;
    return std::span{types};
  });
  EXPECT_TRUE(asked_after_a_change);
  EXPECT_EQ(host::report_to_json(read), host::report_to_json(report));

  json unknown = host::report_to_json(report);
  unknown["results"][0]["outcome"] = 3;
  EXPECT_THROW(std::ignore = host::report_from_json(unknown, [&](bool) { return std::span{types}; }), host::Malformed);
}

TEST(Host, ACrashedHostClosesItsDeviceAndTheDeviceOpensAgain) {
  Server server;
  auto const other = server.open("sim:vna");
  auto const crashing = server.open("hostile:x?abort=acquire");
  server.send("device.watch", {{"device", crashing}, {"streams", {{"trace", "all"}}}});
  auto const closed = server.event("device.closed", crashing);
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ((*closed)["params"]["reason"]["code"], "disconnected") << *closed;
  auto const message = (*closed)["params"]["reason"]["message"].get<std::string>();
  EXPECT_NE(message.find("hostile plugin host"), std::string::npos) << *closed;
#ifndef _WIN32
  EXPECT_NE(message.find("signal 6"), std::string::npos) << *closed;
#endif
  EXPECT_TRUE(server.streams(other, "s_parameters")) << "the other device goes on";
  auto const again = server.open("hostile:x?abort=acquire");
  EXPECT_FALSE(again.empty());
  server.manager.reset();
  EXPECT_NO_CHILDREN();
}

TEST(Host, AResultBeyondTheMessageLimitEndsTheHostInsteadOfTheCallWaiting) {
  Server server;
  auto const device = server.open("hostile:x?big=run");
  server.watch(device);
  server.send("device.run", {{"device", device}, {"action", "count"}, {"args", json::object()}});
  EXPECT_TRUE(server.event("device.closed", device, 60s).has_value()); // over 64 MB of text are made first
  server.manager.reset();
  EXPECT_NO_CHILDREN();
}

TEST(Host, AHostThatGivesUpEndsItsSessionFirst) {
  auto const file = fresh_file();
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x?big=run&linger=" + file.string(), listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  EXPECT_FALSE((*device)->run("count", {}, listener).has_value());
  device->reset();
  EXPECT_TRUE(std::filesystem::exists(file));
  std::filesystem::remove(file);
}

TEST(Host, AnExceptionOfTheJsonLibraryOutOfThePluginIsADeviceError) {
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x?throw=json", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const results = (*device)->run("count", {}, listener);
  ASSERT_FALSE(results.has_value());
  EXPECT_EQ(results.error().code, device::Code::device_error) << results.error().message;
  EXPECT_TRUE((*device)->read({}, listener).has_value()) << "the host goes on";
}

TEST(Host, AHostThatEndsBetweenAWriteAndItsSchemaIsDisconnected) {
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x?abort=schema", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const report = (*device)->write({{"level", 5.0}}, listener);
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, device::Code::disconnected) << report.error().message;
}

TEST(Host, AFrameBeyondTheMessageLimitIsLeftOutAndSaid) {
  Listener listener;
  auto driver = hostile();
  auto device = driver.open("hostile:x?big=frame", listener, listener);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  std::ignore = (*device)->schema();
  auto const acquired = (*device)->acquire(listener);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_FALSE(listener.frames.empty()) << "the frames after it arrive";
  EXPECT_TRUE(std::ranges::any_of(listener.logs, [](std::string const &line) { return line.contains("beyond the message limit"); }));
}

TEST(Host, TwoHostsRunAtOnceAndDiscoveryListsAsInProcess) {
  Server server;
  auto const found = server.call("devices.discover", json::object());
  ASSERT_TRUE(found.contains("result")) << found;
  auto const &devices = found["result"]["devices"];
  EXPECT_TRUE(std::ranges::any_of(devices, [](json const &entry) { return entry["address"] == "hostile:x" && entry["serial"] == "H1"; })) << found;
  EXPECT_TRUE(std::ranges::any_of(devices, [](json const &entry) { return entry["address"] == "sim:analyzer"; })) << found;
  auto const first = server.open("sim:analyzer");
  auto const second = server.open("sim:vna");
  EXPECT_TRUE(server.streams(first, "spectrum"));
  EXPECT_TRUE(server.streams(second, "s_parameters"));
#ifndef _WIN32
  EXPECT_EQ(children().size(), 2U) << "one host per device, none left of the discovery";
#endif
  server.manager.reset();
  EXPECT_NO_CHILDREN();
}

#ifndef _WIN32
TEST(Host, TheMarkerFileAndTheOverrideDecideWhereAPluginRuns) {
  Server marked;
  marked.open("hostile:x");
  EXPECT_EQ(children().size(), 1U);
  marked.manager.reset();
  Server overridden{{}, {{"hostile", false}}};
  overridden.open("hostile:x");
  overridden.open("sim:analyzer");
  EXPECT_NO_CHILDREN();
}
#endif

void expect_bounded_shutdown(Server &server) {
  auto const begin = steady_clock::now();
  server.manager.reset();
  EXPECT_LT(steady_clock::now() - begin, test_support::latency(8s));
  EXPECT_NO_CHILDREN();
}

TEST(Host, AHungDiscoveryIsStoppedAndTheRoundAnswers) {
  Server server{{"hostile:discover"}};
  auto const found = server.call("devices.discover", json::object(), 15s);
  ASSERT_TRUE(found.contains("result")) << found;
  auto const &devices = found["result"]["devices"];
  EXPECT_TRUE(std::ranges::any_of(devices, [](json const &entry) { return entry["address"] == "sim:analyzer"; })) << found;
  EXPECT_TRUE(std::ranges::none_of(devices, [](json const &entry) { return entry["address"] == "hostile:x"; })) << found;
  EXPECT_NO_CHILDREN();
}

TEST(Host, AHungOpenEndsWithTheShutdown) {
  Server server;
  server.send("device.open", {{"address", "hostile:x?hang=open"}});
  std::ignore = server.next([](json const &) { return false; }, 1s);
  auto const other = server.open("sim:analyzer");
  EXPECT_TRUE(server.streams(other, "spectrum"));
  expect_bounded_shutdown(server);
}

TEST(Host, AHungWriteIsUnresponsiveAndCloseEndsItsHost) {
  Server server;
  auto const device = server.open("hostile:x?hang=write");
  server.watch(device);
  server.send("device.write", {{"device", device}, {"changes", json::array({json::array({"level", 2.0})})}});
  EXPECT_TRUE(server.event("device.unresponsive", device).has_value());
  EXPECT_TRUE(server.call("device.close", {{"device", device}}).contains("result"));
  EXPECT_TRUE(server.event("device.closed", device).has_value());
  EXPECT_NO_CHILDREN();
}

TEST(Host, AHungAcquireIsUnresponsiveAndShutdownEndsItsHost) {
  Server server;
  auto const device = server.open("hostile:x?hang=acquire");
  server.send("device.watch", {{"device", device}, {"streams", {{"trace", "all"}}}});
  EXPECT_TRUE(server.event("device.unresponsive", device).has_value());
  expect_bounded_shutdown(server);
}

TEST(Host, AHungCloseEndsItsHost) {
  Server server;
  auto const device = server.open("hostile:x?hang=close");
  server.watch(device);
  EXPECT_TRUE(server.call("device.close", {{"device", device}}).contains("result"));
  EXPECT_TRUE(server.event("device.closed", device, test_support::latency(8s)).has_value()); // a hung close gets no wait for a session
  expect_bounded_shutdown(server);
}

#ifndef _WIN32

TEST(Host, AHostKilledWhileAcquiringDisconnects) {
  Server server;
  auto const device = server.open("sim:analyzer");
  auto const hosts = children();
  ASSERT_EQ(hosts.size(), 1U);
  ASSERT_TRUE(server.streams(device, "spectrum"));
  ASSERT_EQ(::kill(*hosts.begin(), SIGKILL), 0);
  auto const closed = server.event("device.closed", device);
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ((*closed)["params"]["reason"]["code"], "disconnected") << *closed;
  EXPECT_TRUE(server.streams(server.open("sim:analyzer"), "spectrum"));
  server.manager.reset();
  EXPECT_NO_CHILDREN();
}

// The server's worker threads end before its runners close.
TEST(Host, AHostOutlivesTheThreadThatOpenedIt) {
  Listener listener;
  auto driver = hostile();
  device::Result<std::unique_ptr<device::Device>> device;
  std::thread([&] { device = driver.open("hostile:x", listener, listener); }).join();
  std::this_thread::sleep_for(200ms);
  ASSERT_TRUE(device.has_value());
  EXPECT_TRUE((*device)->read({}, listener).has_value());
}

TEST(Host, TwentyOpensAndClosesLeaveNoProcessOrDescriptor) {
  Listener listener;
  auto driver = host::HostedDriver{"sim", RFBENCH_UT_MODULE_SIM, program};
  auto const open_once = [&] { EXPECT_TRUE(driver.open("sim:analyzer", listener, listener).has_value()); };
  open_once(); // whatever the first one sets up stays
  auto const before = descriptors();
  for(int i = 0; i < 20; ++i) {
    open_once();
  }
  EXPECT_EQ(descriptors(), before);
  EXPECT_NO_CHILDREN();
}

// The process AKilledServerTakesItsHostsWithIt starts: writes the ids of its hosts to the descriptor and kills itself.
TEST(Host, DISABLED_AServerToKill) {
  char const *const descriptor = std::getenv("RFBENCH_TEST_HOSTS_FD"); // NOLINT(concurrency-mt-unsafe): nothing sets the environment here
  ASSERT_NE(descriptor, nullptr);
  Listener listener;
  auto driver = hostile();
  auto idle = driver.open("hostile:x", listener, listener);
  auto hung = driver.open("hostile:x?hang=write", listener, listener);
  for(pid_t const pid : children()) {
    std::ignore = ::write(std::stoi(descriptor), &pid, sizeof(pid));
  }
  std::thread([&] { std::ignore = (*hung)->write({{"level", 1.0}}, listener); }).detach();
  std::this_thread::sleep_for(200ms);
  std::ignore = ::raise(SIGKILL);
}

TEST(Host, AKilledServerTakesItsHostsWithIt) {
  std::array<int, 2> ends{};
  ASSERT_EQ(::pipe(ends.data()), 0);
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no other thread of the tests reads the environment
  ASSERT_EQ(::setenv("RFBENCH_TEST_HOSTS_FD", std::to_string(ends[1]).c_str(), 1), 0);
  pid_t const server = ::fork();
  if(server == 0) {
    // a forked copy lacks the thread that starts the hosts, so the program runs anew
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): execl's interface is variadic
    ::execl("/proc/self/exe", "ut_host", "--gtest_filter=Host.DISABLED_AServerToKill", "--gtest_also_run_disabled_tests", nullptr);
    ::_exit(1);
  }
  ::close(ends[1]);
  std::vector<pid_t> hosts;
  for(pid_t pid = 0; ::read(ends[0], &pid, sizeof(pid)) == sizeof(pid);) {
    hosts.push_back(pid);
    if(hosts.size() == 2) {
      break;
    }
  }
  ::close(ends[0]);
  ::waitpid(server, nullptr, 0);
  ASSERT_EQ(hosts.size(), 2U);
  for(pid_t const pid : hosts) {
    bool const ended = gone(pid, test_support::latency(5s));
    EXPECT_TRUE(ended) << "host " << pid << " outlived its server";
    if(!ended) {
      ::kill(pid, SIGKILL);
    }
  }
}

TEST(Host, AHostThatBreaksTheProtocolIsStopped) {
  auto const script = std::filesystem::temp_directory_path() / ("rfbench_badhost_" + std::to_string(::getpid()));
  auto const answer = script.string() + ".answer";
  auto const message = [](std::string const &payload) {
    auto const length = static_cast<std::uint32_t>(payload.size());
    return std::string{std::bit_cast<std::array<char, sizeof(length)>>(length).data(), sizeof(length)} + "J" + payload;
  };
  // a length beyond the limit, a result nested too deep, and no JSON
  std::vector<std::string> const answers{std::string("\xff\xff\xff\xff") + "J",
                                         message(R"({"result":)" + std::string(40, '[') + std::string(40, ']') + "}"), message("no")};
  for(auto const &bytes : answers) {
    std::ofstream{answer} << bytes; // NOLINT(cert-err33-c): a file not written fails the expectations below
    std::ofstream{script} << "#!/bin/sh\ncat '" << answer << "' >&3\nexec sleep 30\n";
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);
    Listener listener;
    host::HostedDriver driver{"hostile", hostile_module, script};
    auto const begin = steady_clock::now();
    auto const opened = driver.open("hostile:x", listener, listener);
    ASSERT_FALSE(opened.has_value());
    EXPECT_EQ(opened.error().code, device::Code::disconnected) << opened.error().message;
    EXPECT_LT(steady_clock::now() - begin, test_support::latency(5s));
    EXPECT_NO_CHILDREN();
  }
  std::filesystem::remove(script);
  std::filesystem::remove(answer);
}

TEST(Host, AChildInheritsNoOtherDescriptor) {
  // no close-on-exec, and above the channel's number
  int const open_in_parent = ::fcntl(STDERR_FILENO, F_DUPFD, 10); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): variadic
  ASSERT_GT(open_in_parent, 3);
  auto const before = children();
  // sleep takes the channel's number as one more time to sleep
  auto spawned = transport::ChildProcess::start_with_channel("/bin/sleep", {"5"});
  ASSERT_TRUE(spawned.has_value()) << spawned.error().message;
  std::filesystem::path child;
  for(pid_t const pid : children()) {
    if(!before.contains(pid)) {
      child = "/proc/" + std::to_string(pid);
    }
  }
  // until the program and its loader have no other file open
  std::set<std::string> const expected{"0", "1", "2", "3"};
  std::set<std::string> held;
  std::string name;
  for(auto const end = steady_clock::now() + test_support::latency(2s); (name != "sleep" || held != expected) && steady_clock::now() < end;
      std::this_thread::sleep_for(10ms)) {
    std::ifstream{child / "comm"} >> name;
    held.clear();
    for(auto const &entry : std::filesystem::directory_iterator{child / "fd"}) {
      held.insert(entry.path().filename().string());
    }
  }
  ::close(open_in_parent);
  EXPECT_EQ(held, expected);
}

#endif

} // namespace
