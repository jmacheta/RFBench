// The recordings come from the hardware tests; the only edits are the scripted ones. Discovery runs against a loopback server.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_parse.hpp"
#include "fsh_session.hpp"

#include "rfbench/device/plugin.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/lossy_stream.hpp"
#include "rfbench/test_support/posix.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

constexpr char const *bench_idn = "Rohde&Schwarz,FSH20,120655/030,V3.50";
constexpr char const *keysight_idn = "Keysight Technologies,N9320B,CN0000,A.01";

// Stops by a rule on the spy's log, after a number of frames, or at a time.
// Tells a plugin which level it keeps.
class LoggingHost final : public Host {
public:
  explicit LoggingHost(Level kept) : kept_level{kept} {}

  void log([[maybe_unused]] Level level, std::string message) override {
    std::scoped_lock const lock{mutex};
    logged_lines.push_back(std::move(message));
  }
  [[nodiscard]] Level log_level() const override { return kept_level; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }

  [[nodiscard]] std::vector<std::string> lines() const {
    std::scoped_lock const lock{mutex};
    return logged_lines;
  }

private:
  Level kept_level;
  mutable std::mutex mutex;
  std::vector<std::string> logged_lines;
};

std::vector<std::string> open_logging(char const *name, Level kept) {
  auto replayed = transport::replay(recording(name));
  EXPECT_TRUE(replayed.has_value());
  if(!replayed.has_value()) {
    return {};
  }
  LoggingHost host{kept};
  auto const log = std::make_shared<SpyLog>();
  TestSink sink{log};
  FshOptions options;
  options.status_interval = 1h; // the hardware tests' value, so that open does not poll the status
  auto device = open_fsh(std::move(*replayed), host, sink, options);
  EXPECT_TRUE(device.has_value());
  return host.lines();
}

bool is_traffic(std::string const &line) { return line.starts_with("> ") || line.starts_with("< "); }

class Loopback {
public:
  explicit Loopback(std::string reply) : reply{std::move(reply)} {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) the socket API takes sockaddr*; casting the sockaddr_in* is the C idiom, a byte buffer would be worse
    auto *sock_addr = reinterpret_cast<sockaddr *>(&address);
    EXPECT_EQ(::bind(listener, sock_addr, sizeof(address)), 0);
    socklen_t size = sizeof(address);
    ::getsockname(listener, sock_addr, &size);
    bound_port = ntohs(address.sin_port);
    EXPECT_EQ(::listen(listener, 8), 0);
    acceptor = std::thread{[this] { accept_loop(); }};
  }
  ~Loopback() {
    stop_requested.store(true);
    acceptor.join();
    for(auto &handler : handlers) {
      handler.join();
    }
    rfbench::test_support::close_socket(listener);
  }
  Loopback(Loopback const &) = delete;
  Loopback &operator=(Loopback const &) = delete;
  Loopback(Loopback &&) = delete;
  Loopback &operator=(Loopback &&) = delete;

  [[nodiscard]] std::uint16_t port() const { return bound_port; }
  [[nodiscard]] int connections() const { return connection_count.load(); }
  [[nodiscard]] std::vector<std::string> received() const {
    std::scoped_lock const lock{mutex};
    return received_lines;
  }

private:
  void accept_loop() const {
    while(!stop_requested.load()) {
      pollfd wanted{.fd = listener, .events = POLLIN, .revents = 0};
      if(poll(&wanted, 1, 20) > 0) {
        auto const client_fd = ::accept(listener, nullptr, nullptr);
        if(client_fd >= 0) {
          ++connection_count;
          handlers.emplace_back([this, client_fd] { serve(client_fd); });
        }
      }
    }
  }
  void serve(rfbench::test_support::socket_t client_fd) const {
    std::string pending;
    while(!stop_requested.load()) {
      pollfd wanted{.fd = client_fd, .events = POLLIN, .revents = 0};
      if(poll(&wanted, 1, 20) <= 0) {
        continue;
      }
      std::array<char, 256> buffer{};
      auto const got = ::recv(client_fd, buffer.data(), static_cast<int>(buffer.size()), 0);
      if(got <= 0) {
        break;
      }
      pending.append(buffer.data(), static_cast<std::size_t>(got));
      for(auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
        std::string const line = pending.substr(0, end);
        pending.erase(0, end + 1);
        {
          std::scoped_lock const lock{mutex};
          received_lines.push_back(line);
        }
        if(line == "*IDN?" && !reply.empty()) {
          (void)rfbench::test_support::send_text(client_fd, reply + "\n");
        }
      }
    }
    rfbench::test_support::close_socket(client_fd);
  }

  std::string reply;
  rfbench::test_support::socket_t listener = ::socket(AF_INET, SOCK_STREAM, 0);
  std::uint16_t bound_port = 0;
  std::atomic<bool> stop_requested{false};
  mutable std::atomic<int> connection_count{0};
  mutable std::mutex mutex;
  mutable std::vector<std::string> received_lines;
  std::thread acceptor;
  mutable std::vector<std::thread> handlers;
};

DiscoveryContext context_with(std::vector<std::string> configured, std::chrono::milliseconds time = 30s) {
  DiscoveryContext context;
  context.configured = std::move(configured);
  context.deadline = std::chrono::steady_clock::now() + time;
  return context;
}

TEST(Fsh, TheFshModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_FSH);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "fsh");
  EXPECT_TRUE((*library)->driver().discover(DiscoveryContext{}).empty()); // an empty context touches no network
}

TEST(Fsh, AnIdnReplyIsAnFshOnlyForTheFourModels) {
  EXPECT_TRUE(is_fsh_idn(bench_idn));
  for(auto const *model : {"FSH4", "FSH8", "FSH13"}) {
    EXPECT_TRUE(is_fsh_idn(std::string{"Rohde&Schwarz,"} + model + ",1,V1")) << model;
  }
  EXPECT_FALSE(is_fsh_idn(keysight_idn));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH20,1"));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH5,1,V1"));
}

// Converting them would overflow the register.
TEST(Fsh, AStatusNumberOutsideTheRegisterRangeIsADeviceError) {
  for(std::string_view const reply : {"22222222222;2", "3;9999999999", "8888848888;4", "3;33333333333"}) {
    auto const flags = fsh_flags(reply);
    ASSERT_FALSE(flags.has_value()) << reply;
    EXPECT_EQ(flags.error().code, Code::device_error) << reply;
  }
}

TEST(Fsh, FshRepliesOfAnotherShapeAreDeviceErrors) {
  std::string const example =
      "1000000000.000000;10000000.000000;100000.000000;0;1000.000000;0;RMS;WRIT;1;-40;0.000000;10.000000;0;0;0.250000;1;IMM;NEG;50."
      "000000;INT;100.000000;DBM;0.000000;10.000000;LOG;50.000000;1000000.000000";
  auto const good = parse_fsh_settings(example);
  ASSERT_TRUE(good.has_value());
  EXPECT_DOUBLE_EQ(good->center_hz, 1e9);
  EXPECT_EQ(good->detector, "RMS");
  EXPECT_TRUE(good->sweep_time_auto);
  EXPECT_DOUBLE_EQ(good->display_range_db, 100); // field 21
  EXPECT_EQ(good->unit, "DBM");                  // field 22
  EXPECT_DOUBLE_EQ(good->freq_offset_hz, 0);     // field 23
  EXPECT_DOUBLE_EQ(good->ref_position_pct, 10);  // field 24
  EXPECT_EQ(good->y_scale, "LOG");               // field 25
  EXPECT_DOUBLE_EQ(good->trigger_level_pct, 50); // field 26
  EXPECT_DOUBLE_EQ(good->center_step_hz, 1e6);   // field 27
  // The fields are numbered 1–27.
  auto const with_field = [](std::string const &reply, std::size_t field, std::string const &text) {
    std::string out;
    std::size_t start = 0;
    for(std::size_t current = 1;; ++current) {
      auto const end = reply.find(';', start);
      out += current == field ? text : reply.substr(start, end == std::string::npos ? end : end - start);
      if(end == std::string::npos) {
        break;
      }
      out += ';';
      start = end + 1;
    }
    return out;
  };
  std::vector<std::string> const bad_replies{
      example.substr(0, example.rfind(';')), // 26 fields: the center step joined away
      with_field(example, 1, "x"),           // no number in field 1
      with_field(example, 7, "XYZ"),         // no detector in field 7
      with_field(example, 17, "XYZ"),        // no trigger source in field 17
      with_field(example, 21, "x"),          // no number in field 21
      with_field(example, 22, "XYZ"),        // no unit in field 22
      with_field(example, 23, "x"),          // no number in field 23
      with_field(example, 24, "x"),          // no number in field 24
      with_field(example, 25, "XYZ"),        // no Y scale in field 25
      with_field(example, 26, "x"),          // no number in field 26
      with_field(example, 27, "x"),          // no number in field 27
  };
  for(auto const &reply : bad_replies) {
    auto const parsed = parse_fsh_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  auto const parsed_video = parse_fsh_settings(with_field(example, 17, "VID"));
  ASSERT_TRUE(parsed_video.has_value());
  EXPECT_EQ(parsed_video->trigger_source, "VID");
  std::string short_trace;
  for(int i = 0; i < 630; ++i) {
    short_trace += (i == 0 ? "-90.5" : ",-90.5");
  }
  auto const trace = parse_fsh_trace(short_trace);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().code, Code::device_error);
  EXPECT_TRUE(parse_fsh_trace(short_trace + ",-90.5").has_value());
  auto const charge = parse_fsh_charge("150");
  ASSERT_FALSE(charge.has_value());
  EXPECT_EQ(charge.error().code, Code::device_error);
  auto const no_battery = parse_fsh_charge("99.1e+36");
  ASSERT_TRUE(no_battery.has_value());
  EXPECT_FALSE(no_battery.value().has_value()); // no battery
  auto const running_charge = parse_fsh_charge("57.5");
  ASSERT_TRUE(running_charge.has_value());
  EXPECT_DOUBLE_EQ(*running_charge.value(), 57.5);
  auto const both = fsh_flags("1024;4");
  ASSERT_TRUE(both.has_value());
  EXPECT_TRUE(both->uncalibrated);
  EXPECT_TRUE(both->overload);
  auto const temperature = fsh_flags("16;0");
  EXPECT_TRUE(temperature->uncalibrated);
  EXPECT_FALSE(temperature->overload);
  auto const none = fsh_flags("0;0");
  EXPECT_FALSE(none->uncalibrated);
  EXPECT_FALSE(none->overload);
  EXPECT_FALSE(fsh_flags("1").has_value());
  auto const state = parse_fsh_gps_state("0;0;1");
  ASSERT_TRUE(state.has_value());
  EXPECT_FALSE(state->receiver);
  EXPECT_FALSE(state->connected);
  EXPECT_DOUBLE_EQ(state->correction, 1);
  EXPECT_FALSE(parse_fsh_gps_state("0;0").has_value());   // two fields
  EXPECT_FALSE(parse_fsh_gps_state("x;0;1").has_value()); // no number in the receiver state
  EXPECT_FALSE(parse_fsh_gps_state("0;0;x").has_value()); // no number in the correction
  EXPECT_FALSE(parse_fsh_gps_state("2;0;1").has_value()); // the receiver state is not 0 or 1
  EXPECT_FALSE(parse_fsh_gps_state("0;2;1").has_value()); // the connection is not 0 or 1
  auto const position = parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;LOW");
  ASSERT_TRUE(position.has_value());
  EXPECT_TRUE(position->valid);
  EXPECT_EQ(position->fix, "low");
  EXPECT_DOUBLE_EQ(*position->latitude, dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(*position->longitude, dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(*position->altitude, 554.1);
  EXPECT_EQ(*position->satellites, 8);
  auto const no_fix = parse_fsh_gps_position("0;0,0,0.000;0,0,0.000;0.0;0;INS");
  ASSERT_TRUE(no_fix.has_value());
  EXPECT_FALSE(no_fix->valid);
  EXPECT_EQ(no_fix->fix, "none");
  EXPECT_FALSE(no_fix->latitude.has_value());
  EXPECT_FALSE(no_fix->satellites.has_value());
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8").has_value());      // five fields
  EXPECT_FALSE(parse_fsh_gps_position("2;48,7,40.0;11,36,46.2;554.1;8;LOW").has_value());  // the validity is not 0 or 1
  EXPECT_FALSE(parse_fsh_gps_position("1;48.0,7.0;11,36,46.2;554.1;8;LOW").has_value());   // no seconds in the latitude
  EXPECT_FALSE(parse_fsh_gps_position("1;x,7,40.0;11,36,46.2;554.1;8;LOW").has_value());   // no number in the degrees
  EXPECT_FALSE(parse_fsh_gps_position("1;48,x,40.0;11,36,46.2;554.1;8;LOW").has_value());  // no number in the minutes
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;x;8;LOW").has_value());      // no number in the altitude
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;x;LOW").has_value());  // no number in the satellites
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;XYZ").has_value());  // a quality that matches none
  EXPECT_FALSE(parse_fsh_gps_position("1;48,7,40.0;11,36,46.2;554.1;8;LOWX").has_value()); // a quality that matches none
  EXPECT_TRUE(parse_fsh_gps_position("1;-48,7,40.0;11,36,46.2;554.1;8;MED").has_value());  // the sign and a shorter quality
  std::string real32 = "#42524";
  real32.append(2524, static_cast<char>(0xC2));
  real32 += '\n';
  ASSERT_EQ(real32.size(), 2531U);
  auto const real32_ok = parse_fsh_real32_trace(real32);
  ASSERT_TRUE(real32_ok.has_value());
  EXPECT_EQ(real32_ok->size(), 631U);
  std::string another_header = real32;
  another_header[1] = '3';
  auto const bad_header = parse_fsh_real32_trace(another_header);
  ASSERT_FALSE(bad_header.has_value());
  EXPECT_EQ(bad_header.error().code, Code::device_error);
  std::string wrong_count = real32;
  wrong_count.replace(2, 4, "2525");
  auto const bad_count = parse_fsh_real32_trace(wrong_count);
  ASSERT_FALSE(bad_count.has_value());
  EXPECT_EQ(bad_count.error().code, Code::device_error);
  auto const bad_length = parse_fsh_real32_trace(real32.substr(0, 2530));
  ASSERT_FALSE(bad_length.has_value());
  EXPECT_EQ(bad_length.error().code, Code::device_error);
  // The FSH's own reply: two disk numbers, then 9 fields per file; one name holds a space.
  std::string const bench_catalog_reply = "8269824,7643136,BBHA9120,pritrd,8421,2023,07,25,13,14,48,"
                                          "HA-Z350 700-4000,pritrd,7069,2023,07,25,13,14,48,"
                                          "FSH-Z38,sectrd,214,2023,07,25,13,14,48,"
                                          "RFEX_Dummy,isotrd,251,2023,07,25,13,14,48";
  auto const catalog = parse_fsh_transducer_catalog(bench_catalog_reply);
  ASSERT_TRUE(catalog.has_value());
  EXPECT_EQ(catalog->size(), 4U);
  EXPECT_EQ((*catalog)[1].name, "HA-Z350 700-4000");
  EXPECT_EQ((*catalog)[1].extension, "pritrd");
  EXPECT_EQ((*catalog)[3].extension, "isotrd");
  for(auto const &bad : {std::string{"8269824"}, std::string{"1,2,3,pritrd,4,2023,07,25,13,14"}, std::string{"1,2,pritrd,4,x,2023,07,25,13,14"}}) {
    auto const parsed = parse_fsh_transducer_catalog(bad);
    ASSERT_FALSE(parsed.has_value()) << bad;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  std::string const nan_example = "1550000000.000000;2900000000.000000;10000.000000;0.363000;1;1;WRIT;S22;-40.000000;0;0";
  auto const nan_good = parse_fsh_nan_settings(nan_example);
  ASSERT_TRUE(nan_good.has_value());
  EXPECT_DOUBLE_EQ(nan_good->center_hz, 1.55e9);
  EXPECT_DOUBLE_EQ(nan_good->span_hz, 2.9e9);
  EXPECT_DOUBLE_EQ(nan_good->if_bandwidth_hz, 10e3);
  EXPECT_DOUBLE_EQ(nan_good->sweep_time_s, 0.363);
  EXPECT_TRUE(nan_good->sweep_time_auto);
  EXPECT_EQ(nan_good->sweep_count, 1);
  EXPECT_EQ(nan_good->trace_mode, "WRIT");
  EXPECT_EQ(nan_good->s_parameter, "S22");
  EXPECT_DOUBLE_EQ(nan_good->tg_level_dbm, -40);
  EXPECT_FALSE(nan_good->user_calibration);
  std::vector<std::string> const nan_bad{
      nan_example + ";0",                // twelve fields
      with_field(nan_example, 1, "x"),   // no number in field 1
      with_field(nan_example, 3, "x"),   // no number in field 3
      with_field(nan_example, 9, "x"),   // no number in field 9
      with_field(nan_example, 11, "x"),  // no number in field 11
      with_field(nan_example, 7, "XYZ"), // no trace mode in field 7
      with_field(nan_example, 8, "S33"), // no S-parameter in field 8
      with_field(nan_example, 10, "2"),  // the user calibration is not 0 or 1
      with_field(nan_example, 11, "2"),  // the continuous sweep is not 0 or 1
  };
  for(auto const &reply : nan_bad) {
    auto const parsed = parse_fsh_nan_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  auto const nan_poll = parse_fsh_nan_poll("1024;4;" + nan_example);
  ASSERT_TRUE(nan_poll.has_value());
  EXPECT_TRUE(nan_poll->flags.uncalibrated);
  EXPECT_TRUE(nan_poll->flags.overload);
  EXPECT_EQ(nan_poll->settings.s_parameter, "S22");
  EXPECT_DOUBLE_EQ(nan_poll->settings.tg_level_dbm, -40);
  EXPECT_FALSE(parse_fsh_nan_poll("1024;4;" + nan_example.substr(0, nan_example.rfind(';'))).has_value()); // twelve fields
  EXPECT_FALSE(parse_fsh_nan_poll("x;4;" + nan_example).has_value());                                      // no number in the first status field
  EXPECT_FALSE(parse_fsh_nan_poll("1024;4294967296;" + nan_example).has_value());                          // the flag is outside the register range
}

TEST(Fsh, AnFshAtAConfiguredAddressIsDiscovered) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(server.port())}));
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "fsh:127.0.0.1:" + std::to_string(server.port()));
  EXPECT_EQ(found[0].label, "R&S FSH20");
  EXPECT_EQ(found[0].serial, "120655/030");
  EXPECT_FALSE(found[0].in_use);
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.received(), std::vector<std::string>{"*IDN?"});

  Loopback const second{bench_idn};
  auto const port_text = std::to_string(second.port());
  auto const twice = driver.discover(context_with({"fsh:LOCALHOST:" + port_text, "fsh:localhost:" + port_text}));
  ASSERT_EQ(twice.size(), 1U);
  EXPECT_EQ(twice[0].address, "fsh:LOCALHOST:" + port_text); // the first spelling
  EXPECT_EQ(second.connections(), 1);
}

TEST(Fsh, AConfiguredAddressThatIsNoFshOrSilentIsNotListed) {
  FshDriver driver;
  Loopback const keysight{keysight_idn};
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(keysight.port())})).empty());

  std::uint16_t closed_port = 0; // a port nobody listens on
  {
    Loopback const temporary{""};
    closed_port = temporary.port();
  }
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(closed_port)})).empty());

  Loopback const silent{""};
  auto const start = std::chrono::steady_clock::now();
  auto const context = context_with({"fsh:127.0.0.1:" + std::to_string(silent.port())}, 1000ms);
  EXPECT_TRUE(driver.discover(context).empty());
  EXPECT_LE(std::chrono::steady_clock::now(), context.deadline + rfbench::test_support::latency(200ms));
  EXPECT_GE(seconds_since(start), 0.9);
}

TEST(Fsh, AnOpenFshIsListedInUseWithoutConnecting) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const address = "fsh:127.0.0.1:" + std::to_string(server.port());
  auto context = context_with({address});
  context.open = {address};
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_TRUE(found[0].in_use);
  EXPECT_EQ(found[0].label, "R&S FSH");
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, DiscoveryTouchesNoOtherPluginsAddress) {
  Loopback const server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(context_with({"tinysa:/dev/x", "sim:analyzer", "tinysa:127.0.0.1:" + std::to_string(server.port())}));
  EXPECT_TRUE(found.empty());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, AnFshOnUsbIsListedWithoutConnecting) {
  FshDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 1s;
  context.usb = {
      transport::UsbDevice{.vendor_id = 0x0aad, .product_id = 0x0001, .serial = "", .product = "FSH20", .manufacturer = "Rohde & Schwarz"}};
  auto found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "fsh:172.16.10.10");
  EXPECT_EQ(found[0].label, "R&S FSH20 on USB");
  EXPECT_FALSE(found[0].in_use);
  context.open = {"fsh:172.16.10.10"};
  EXPECT_TRUE(driver.discover(context).at(0).in_use);
  context.open.clear();
  context.usb = {transport::UsbDevice{.vendor_id = 0x0483, .product_id = 0x0001, .serial = "", .product = "FSH20", .manufacturer = ""},
                 transport::UsbDevice{.vendor_id = 0x0aad, .product_id = 0x0001, .serial = "", .product = "FSH5", .manufacturer = ""}};
  EXPECT_TRUE(driver.discover(context).empty());
}

TEST(Fsh, AnotherInstrumentFailsOpen) {
  Loopback const server{keysight_idn};
  FshDriver driver;
  QuietHost host;
  TestSink sink{std::make_shared<SpyLog>()};
  auto const opened = driver.open("fsh:127.0.0.1:" + std::to_string(server.port()), host, sink);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::unsupported);
  EXPECT_NE(opened.error().message.find(std::string{"this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '"} + keysight_idn + "' to *IDN?"),
            std::string::npos)
      << opened.error().message;
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.received(), std::vector<std::string>{"*IDN?"});
}

TEST(FshTrace, ATraceHostSeesEveryExchange) {
  auto const lines = open_logging("AFshOpens", Level::trace);
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("> "); }));
  EXPECT_TRUE(std::ranges::any_of(lines, [](std::string const &line) { return line.starts_with("< "); }));
}

TEST(FshTrace, AHostBelowTraceSeesNoExchange) {
  auto const lines = open_logging("AFshOpens", Level::debug);
  EXPECT_FALSE(std::ranges::any_of(lines, &is_traffic)) << "the plugin built a trace line it need not";
}

TEST(Fsh, AnFshOpens) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  EXPECT_EQ(session.device().schema().device_label, "R&S FSH20 (V3.50)");
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const values = session.read();
  EXPECT_EQ(std::get<std::string>(*find(values, "options")), "K40,K42,K43,K15,K16");
  EXPECT_EQ(std::get<std::string>(*find(values, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(*find(values, "continuous")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "battery_percent"))); // mains
  EXPECT_EQ(std::get<std::string>(*find(values, "power_source")), "mains");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.access != Access::write) {
      EXPECT_NE(find(values, parameter.id), nullptr) << "read({}) lacks " << parameter.id;
    }
  }
  EXPECT_EQ(session.write({{Id{"continuous"}, Value{false}}}).settings_sequence, 1U); // the sequence after open
}

// `*CLS` goes because a stale error-queue entry of another program would fail the first checked command.
TEST(Fsh, AnFshOpenSendsNoResetCommand) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0); // without the error queries that follow every checked command
  std::vector<std::string> const head{"*IDN?\n",
                                      "*OPT?\n",
                                      "*CLS\n",
                                      "INST?\n",
                                      settings_query_text,
                                      "SYST:POW:SOUR?\n",
                                      "SYST:POW:STAT?\n",
                                      "MMEM:CDIR?\n",
                                      "MMEM:CDIR '\\Public\\Transducers'\n",
                                      "MMEM:CAT?\n",
                                      "MMEM:CDIR '\\Public'\n",
                                      "CORR:TRAN1:SEL?\n",
                                      "CORR:TRAN2:SEL?\n",
                                      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n",
                                      gps_state_query_text};
  ASSERT_GE(sent.size(), head.size());
  EXPECT_TRUE(std::equal(head.begin(), head.end(), sent.begin()));
}

TEST(Fsh, AnFshCloseOfAnIdleDeviceWritesNothing) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_entries = session.log().size();
  auto device = session.take();
  device.reset(); // the close of an idle device
  EXPECT_EQ(session.log().size(), open_entries) << "the close wrote something";
}

TEST(Fsh, AnFshOpenedInNetworkModeStaysInIt) {
  auto state = fake_state("NAN");
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0);
  EXPECT_EQ(std::ranges::count_if(sent, [](auto const &line) { return line.starts_with("INST "); }), 0) << "the open sent a mode command";
  std::vector<std::string> const head{"*IDN?\n", "*OPT?\n", "*CLS\n", "INST?\n", nan_settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n"};
  EXPECT_EQ(sent, head);
  EXPECT_EQ(state->mode, "NAN");
  EXPECT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  EXPECT_EQ(session.sink().busy_count(), 0U);
  auto const mode = session.read({Id{"mode"}});
  EXPECT_EQ(std::get<std::string>(mode.at(0).second), "network_analyzer");
  // The transducers and the GPS state: the network analyzer mode does not answer them.
  auto const mark = session.log().size();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const back = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(back, std::string{"MMEM:CAT?\n"}), back.end());
  EXPECT_NE(std::ranges::find(back, std::string{gps_state_query_text}), back.end());
  EXPECT_FALSE(session.device().schema().parameters.empty());
}

TEST(Fsh, AnFshInAThirdModeFailsOpenAndIsNotSwitched) {
  auto state = fake_state("REC");
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_FALSE(session.ok());
  EXPECT_EQ(session.code(), Code::device_error);
  EXPECT_NE(session.message().find("the FSH is in the mode REC"), std::string::npos) << session.message();
  EXPECT_EQ(state->mode, "REC");
  EXPECT_EQ(session.log().count_writes("INST SAN\n", ""), 0);
}

TEST(Fsh, AnFshThatLeavesForAThirdModeIsReportedOnce) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->mode = "REC";
  auto first = session.fresh_sink();
  EXPECT_FALSE(session.device().acquire(first).has_value());
  EXPECT_EQ(first.changed().size(), 1U);
  auto second = session.fresh_sink();
  EXPECT_FALSE(session.device().acquire(second).has_value());
  EXPECT_TRUE(second.changed().empty()) << "the retry reports the same mode again";
}

TEST(Fsh, AnFshWhoseTransducerCatalogFailsGoesBackToItsDirectory) {
  auto state = fake_state();
  state->answers["MMEM:CAT?"] = "no catalog\n";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_FALSE(session.ok());
  auto const sent = session.log().writes_from(0);
  auto const asked = std::ranges::find(sent, std::string{"MMEM:CAT?\n"});
  ASSERT_NE(asked, sent.end());
  EXPECT_NE(std::find(asked, sent.end(), std::string{"MMEM:CDIR '\\Public'\n"}), sent.end());
}

TEST(Fsh, NoFshRecordingContainsAnUnlistedCommand) {
  std::vector<std::string> const exact{
      "*IDN?",
      "*OPT?",
      "*CLS",
      "INST?",
      "INST SAN",
      "INST NAN",
      "INIT:CONT OFF",
      "INIT:CONT ON",
      "FORM ASC",
      "FORM REAL,32",
      "FREQ:MODE SWE",
      "TRIG:SOUR IMM",
      "*CLS;:INIT;*OPC",
      "*ESR?",
      "STAT:QUES?;:STAT:QUES:POW?",
      "TRAC:DATA? TRACE1",
      "TRAC:DATA? TRACE2",
      "CAL:STAT?",
      "MEAS:FORM MPH",
      "SOUR:TG:AUTO?",
      "SOUR:TG:AUTO ON",
      "ABOR",
      "SYST:POW:SOUR?",
      "SYST:POW:STAT?",
      "SYST:ERR?",
      "MMEM:CDIR?",
      "MMEM:CAT?",
      "CORR:TRAN1:SEL?",
      "CORR:TRAN2:SEL?",
      "CORR:TRAN1:STAT?",
      "CORR:TRAN2:STAT?",
      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?",
      "CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
      "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
      "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?",
      "CALC:MARK1:COUN:FREQ?",
      "CALC:MARK1:FUNC:NOIS:RES?",
      "CALC:MARK1:FUNC:NDBD:FREQ?",
      "CALC:MARK1:FUNC:NDBD:RES?",
      std::string{status_poll_text, std::string_view{status_poll_text}.size() - 1},
      std::string{settings_query_text, std::string_view{settings_query_text}.size() - 1},
      std::string{gps_state_query_text, std::string_view{gps_state_query_text}.size() - 1},
      std::string{gps_position_query_text, std::string_view{gps_position_query_text}.size() - 1},
      std::string{nan_settings_query_text, std::string_view{nan_settings_query_text}.size() - 1},
      std::string{nan_status_poll_text, std::string_view{nan_status_poll_text}.size() - 1}};
  std::vector<std::string> const with_argument{"FREQ:SPAN ",
                                               "FREQ:CENT ",
                                               "FREQ:STAR ",
                                               "FREQ:STOP ",
                                               "FREQ:OFFS ",
                                               "FREQ:CENT:STEP ",
                                               "BAND ",
                                               "BAND:VID ",
                                               "BAND:AUTO ",
                                               "BAND:VID:AUTO ",
                                               "INP:ATT:AUTO ",
                                               "SWE:TIME:AUTO ",
                                               "INP:GAIN:STAT ",
                                               "DISP:TRAC:MODE ",
                                               "DET ",
                                               "DISP:TRAC:Y ",
                                               "DISP:TRAC:Y:RLEV ",
                                               "DISP:TRAC:Y:RLEV:OFFS ",
                                               "DISP:TRAC:Y:RPOS ",
                                               "DISP:TRAC:Y:SPAC ",
                                               "INP:ATT ",
                                               "SWE:TIME ",
                                               "SWE:COUN ",
                                               "UNIT:POW ",
                                               "MMEM:CDIR ",
                                               "CORR:TRAN1:SEL ",
                                               "CORR:TRAN2:SEL ",
                                               "CORR:TRAN1 ",
                                               "CORR:TRAN2 ",
                                               "SYST:POS:GPS ",
                                               "TRIG:SOUR ",
                                               "TRIG:LEV:VID ",
                                               "TRIG:SLOP ",
                                               "INP:IMP ",
                                               "ROSC:SOUR ",
                                               "CALC:MARK1 ",
                                               "CALC:MARK1:X ",
                                               "CALC:MARK1:COUN ",
                                               "CALC:MARK1:FUNC:NOIS ",
                                               "CALC:MARK1:FUNC:NDBD ",
                                               "CALC:MARK1:FUNC:NDBD:STAT ",
                                               "MEAS:FUNC:SEL ",
                                               "SOUR:TG:POW "};
  std::size_t files = 0;
  for(auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_FSH_DATA}) {
    if(entry.path().extension() != ".jsonl") {
      continue;
    }
    ++files;
    std::ifstream input{entry.path()};
    for(std::string line; std::getline(input, line);) {
      auto const mark = line.find(R"("dir":"tx")");
      if(mark == std::string::npos) {
        continue;
      }
      auto const begin = line.find(R"("data":")", mark) + 8;
      std::string command = line.substr(begin, line.rfind('"') - begin);
      ASSERT_TRUE(command.ends_with("\\n")) << entry.path() << ": " << line;
      command.resize(command.size() - 2);
      bool const known = std::ranges::find(exact, command) != exact.end() || std::ranges::any_of(with_argument, [&](auto const &prefix) {
                           return command.starts_with(prefix) && command.size() > prefix.size();
                         });
      EXPECT_TRUE(known) << entry.path().filename() << " sends '" << command << "'";
      // The tracking generator's commands are the exception to the never-send list.
      bool const tg_command = command.starts_with("SOUR:TG:POW ") || command.starts_with("SOUR:TG:AUTO ON") || command == "SOUR:TG:AUTO?";
      for(auto const *never : {"*RST", "SYST:PRES", "SYST:COMM"}) {
        EXPECT_FALSE(command.starts_with(never)) << "a forbidden command: " << command;
      }
      EXPECT_FALSE(command.starts_with("SOUR:") && !tg_command) << "a forbidden command: " << command;
      if(command.starts_with("INST ")) {
        EXPECT_TRUE(command == "INST SAN" || command == "INST NAN") << "a forbidden mode switch: " << command;
      }
    }
  }
  EXPECT_GE(files, 8U);
}

TEST(Fsh, ALostConnectionIsReportedWhereverItHappens) {
  auto options = Session::default_options();
  options.reply_limit = 10s; // nothing waits for it, and the replays of many threads take their time
  rfbench::test_support::lose_the_connection_everywhere(
      recording("AFshSweepsOnce"), [&](auto stream, auto &host, auto &progress) { return open_fsh(std::move(stream), host, progress, options); },
      [](auto &device, auto &sink) -> rfbench::device::Result<void> {
        auto const written = device.write(standard_write(), sink);
        return written.has_value() ? device.acquire(sink) : std::unexpected(written.error());
      });
}

} // namespace
