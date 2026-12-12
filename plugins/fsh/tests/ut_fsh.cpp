// The fsh plugin replayed against recorded sessions (doc/plugins/fsh.md §5): the recordings are hardware sessions of the hardware tests;
// the only edits are the ones §5 allows. Discovery runs against a loopback server. No hardware is touched here.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include "rfbench/device/plugin.hpp"

#include "fsh_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;

constexpr char const *bench_idn = "Rohde&Schwarz,FSH20,120655/030,V3.50";
constexpr char const *keysight_idn = "Keysight Technologies,N9320B,CN0000,A.01";

std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_FSH_DATA} / (std::string{name} + ".jsonl"); }

bool value_equals(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &a) -> bool {
        using T = std::decay_t<decltype(a)>;
        if constexpr (std::is_same_v<T, device::Table>) {
          auto const &b = std::get<device::Table>(right);
          return a.columns == b.columns && a.rows == b.rows;
        } else {
          return a == std::get<T>(right);
        }
      },
      left);
}

Value const *find(Values const &values, std::string_view id) {
  for (auto const &[name, value] : values) {
    if (name == id) {
      return &value;
    }
  }
  return nullptr;
}

// What the spy saw on the stream: every write the plugin made and every reply it read, in order.
struct Entry {
  bool write;
  std::string data;
};

class SpyLog {
public:
  void add(bool write, std::string_view data) {
    std::lock_guard lock{mutex_};
    entries_.push_back(Entry{write, std::string{data}});
  }
  [[nodiscard]] std::vector<Entry> entries() const {
    std::lock_guard lock{mutex_};
    return entries_;
  }
  [[nodiscard]] std::size_t size() const {
    std::lock_guard lock{mutex_};
    return entries_.size();
  }
  // The writes from an entry on, without the error queries that follow every checked command.
  [[nodiscard]] std::vector<std::string> writes_from(std::size_t first, bool with_error_queries = false) const {
    std::lock_guard lock{mutex_};
    std::vector<std::string> out;
    for (std::size_t i = first; i < entries_.size(); ++i) {
      if (entries_[i].write && (with_error_queries || entries_[i].data != "SYST:ERR?\n")) {
        out.push_back(entries_[i].data);
      }
    }
    return out;
  }
  // How many times `command` was written after the last write of `since` (from `first` on when `since` is empty).
  [[nodiscard]] int count_writes(std::string_view command, std::string_view since, std::size_t first = 0) const {
    std::lock_guard lock{mutex_};
    int count = 0;
    for (std::size_t i = first; i < entries_.size(); ++i) {
      auto const &entry = entries_[i];
      if (!entry.write) {
        continue;
      }
      if (!since.empty() && entry.data == since) {
        count = 0;
      } else if (entry.data == command) {
        ++count;
      }
    }
    return count;
  }

private:
  mutable std::mutex mutex_;
  std::vector<Entry> entries_;
};

class SpyStream final : public transport::Stream {
public:
  SpyStream(std::unique_ptr<transport::Stream> inner, std::shared_ptr<SpyLog> log) : inner_{std::move(inner)}, log_{std::move(log)} {}
  transport::Result<void> write(std::string_view data) override {
    log_->add(true, data);
    return inner_->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner_->read_until(delimiter, timeout);
    if (reply) {
      log_->add(false, *reply);
    }
    return reply;
  }
  void discard_input() override { inner_->discard_input(); }

private:
  std::unique_ptr<transport::Stream> inner_;
  std::shared_ptr<SpyLog> log_;
};

// The Progress and Sink of the replay: it counts what the plugin reports, logs the time of every stop check, and returns a stop
// reason by a rule on the spy's log (the k-th write of a command since another one) or after a number of frames.
class TestSink final : public Sink {
public:
  explicit TestSink(std::shared_ptr<SpyLog> log) : log_{std::move(log)} {}

  void report(double fraction, std::string_view) override {
    std::lock_guard lock{mutex_};
    reports_.push_back(fraction);
  }
  void busy_until(steady_time, std::string_view) override {
    std::lock_guard lock{mutex_};
    ++busy_count_;
  }
  void not_busy() override {
    std::lock_guard lock{mutex_};
    ++not_busy_count_;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    std::lock_guard lock{mutex_};
    stop_times_.push_back(std::chrono::steady_clock::now());
    if (rule_ && log_->count_writes(rule_->command, rule_->since, rule_->first) >= rule_->k) {
      return rule_->reason;
    }
    if (idle_after_ != 0 && frames_.size() >= idle_after_) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::lock_guard lock{mutex_};
    frames_.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::lock_guard lock{mutex_};
    changed_.emplace_back(std::move(values), sequence);
  }
  void schema_changed() override {
    std::lock_guard lock{mutex_};
    ++schema_changes_;
  }

  // The stop reason comes at the first stop check after the k-th write of `command` since the last write of `since`.
  void stop_after(std::string command, int k, StopReason reason, std::string since = {}) {
    std::lock_guard lock{mutex_};
    rule_ = Rule{std::move(command), k, reason, std::move(since), log_->size()};
  }
  void clear_rule() {
    std::lock_guard lock{mutex_};
    rule_.reset();
  }
  void idle_after_frames(std::size_t count) {
    std::lock_guard lock{mutex_};
    idle_after_ = count;
  }

  [[nodiscard]] std::vector<Frame> frames() const {
    std::lock_guard lock{mutex_};
    return frames_;
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::lock_guard lock{mutex_};
    return reports_;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> changed() const {
    std::lock_guard lock{mutex_};
    return changed_;
  }
  [[nodiscard]] std::size_t schema_changes() const {
    std::lock_guard lock{mutex_};
    return schema_changes_;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::lock_guard lock{mutex_};
    return busy_count_;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::lock_guard lock{mutex_};
    return not_busy_count_;
  }
  [[nodiscard]] std::vector<steady_time> stop_times() const {
    std::lock_guard lock{mutex_};
    return stop_times_;
  }
  void forget_stop_times() {
    std::lock_guard lock{mutex_};
    stop_times_.clear();
  }

private:
  struct Rule {
    std::string command;
    int k;
    StopReason reason;
    std::string since;
    std::size_t first; // the log index the rule was set at: earlier writes do not count
  };
  std::shared_ptr<SpyLog> log_;
  mutable std::mutex mutex_;
  mutable std::vector<steady_time> stop_times_;
  std::optional<Rule> rule_;
  std::size_t idle_after_ = 0;
  std::vector<Frame> frames_;
  std::vector<double> reports_;
  std::vector<std::pair<Values, std::uint64_t>> changed_;
  std::size_t schema_changes_ = 0;
  std::size_t busy_count_ = 0;
  std::size_t not_busy_count_ = 0;
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// A host that keeps every line it is given and tells a plugin which level it keeps.
class LoggingHost final : public Host {
public:
  explicit LoggingHost(Level kept) : kept_{kept} {}

  void log(Level, std::string message) override {
    std::lock_guard lock{mutex_};
    lines_.push_back(std::move(message));
  }
  [[nodiscard]] Level log_level() const override { return kept_; }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }

  [[nodiscard]] std::vector<std::string> lines() const {
    std::lock_guard lock{mutex_};
    return lines_;
  }

private:
  Level kept_;
  mutable std::mutex mutex_;
  std::vector<std::string> lines_;
};

/**
 * Opens a recording on a host of one level and gives the lines it logged.
 *
 * @param name the recording
 * @param kept the level the host keeps
 *
 * @return the logged lines
 */
std::vector<std::string> open_logging(char const *name, Level kept) {
  auto replayed = transport::replay(recording(name));
  EXPECT_TRUE(replayed.has_value());
  if (!replayed) {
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

// Whether a line is the trace of one exchange with the device.
bool is_traffic(std::string const &line) { return line.starts_with("> ") || line.starts_with("< "); }

// The largest gap between two stop checks.
double longest_gap_ms(std::vector<steady_time> const &times) {
  double longest = 0;
  for (std::size_t i = 1; i < times.size(); ++i) {
    longest = std::max(longest, std::chrono::duration<double, std::milli>(times[i] - times[i - 1]).count());
  }
  return longest;
}

double seconds_since(steady_time start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

// One replayed session: the recording behind a spy, and the device opened on it.
class Session {
public:
  explicit Session(char const *name, FshOptions options = default_options()) : log_{std::make_shared<SpyLog>()}, sink_{log_} {
    auto replayed = transport::replay(recording(name));
    if (!replayed) {
      message_ = replayed.error().message;
      return;
    }
    auto device = open_fsh(std::make_unique<SpyStream>(std::move(*replayed), log_), host_, sink_, options);
    if (!device) {
      code_ = device.error().code;
      message_ = device.error().message;
      return;
    }
    device_ = std::move(*device);
  }

  static FshOptions default_options() {
    FshOptions options;
    options.status_interval = 1h; // the hardware tests' value
    return options;
  }

  [[nodiscard]] bool ok() const { return device_ != nullptr; }
  [[nodiscard]] std::string const &message() const { return message_; }
  [[nodiscard]] std::optional<Code> const &code() const { return code_; }
  Device &device() { return *device_; }
  std::unique_ptr<Device> take() { return std::move(device_); }
  SpyLog &log() { return *log_; }
  std::shared_ptr<SpyLog> log_ptr() { return log_; }
  TestSink &sink() { return sink_; }
  // A fresh Sink on the same log, for one acquire call.
  [[nodiscard]] TestSink fresh_sink() const { return TestSink{log_}; }

  WriteReport write(Values const &changes) {
    auto report = device_->write(changes, sink_);
    EXPECT_TRUE(report.has_value()) << (report ? "" : report.error().message);
    return report ? *report : WriteReport{};
  }
  Values read(std::vector<Id> const &ids = {}) {
    auto values = device_->read(ids, sink_);
    EXPECT_TRUE(values.has_value()) << (values ? "" : values.error().message);
    return values ? *values : Values{};
  }

private:
  QuietHost host_;
  std::shared_ptr<SpyLog> log_;
  TestSink sink_;
  std::unique_ptr<Device> device_;
  std::string message_;
  std::optional<Code> code_;
};

// The one write of fsh.md §5 after open, as hw_fsh.cpp makes it.
Values standard_write() {
  return {{Id{"sweep.center"}, Value{433.92e6}},
          {Id{"sweep.span"}, Value{2e6}},
          {Id{"rbw.auto"}, Value{false}},
          {Id{"rbw"}, Value{30e3}},
          {Id{"vbw.auto"}, Value{true}},
          {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
          {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
          {Id{"ref_level"}, Value{-30.0}},
          {Id{"attenuation.auto"}, Value{false}},
          {Id{"attenuation"}, Value{10.0}},
          {Id{"preamp"}, Value{false}},
          {Id{"sweep_time.auto"}, Value{true}}};
}

constexpr char const *settings_query_text =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?\n";

// The six transducer ids of fsh.md §4, in schema order; the hardware test reads them in one targeted read.
std::vector<Id> const transducer_ids{
    Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"}, Id{"correction.transducer[1].unit"},
    Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}};

// The parameter of a schema with this id.
Parameter const &parameter_of(Schema const &schema, std::string_view id) {
  for (Parameter const &p : schema.parameters) {
    if (p.id == id) {
      return p;
    }
  }
  ADD_FAILURE() << "the schema holds no " << id;
  static Parameter const fallback{};
  return fallback;
}

class Loopback {
public:
  explicit Loopback(std::string reply) : reply_{std::move(reply)} {
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::bind(listener_, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    socklen_t size = sizeof(address);
    ::getsockname(listener_, reinterpret_cast<sockaddr *>(&address), &size);
    port_ = ntohs(address.sin_port);
    EXPECT_EQ(::listen(listener_, 8), 0);
    acceptor_ = std::thread{[this] { accept_loop(); }};
  }
  ~Loopback() {
    stop_.store(true);
    acceptor_.join();
    for (auto &handler : handlers_) {
      handler.join();
    }
    ::close(listener_);
  }
  Loopback(Loopback const &) = delete;
  Loopback &operator=(Loopback const &) = delete;

  [[nodiscard]] std::uint16_t port() const { return port_; }
  [[nodiscard]] int connections() const { return connections_.load(); }
  [[nodiscard]] std::vector<std::string> received() const {
    std::lock_guard lock{mutex_};
    return received_;
  }

private:
  void accept_loop() {
    while (!stop_.load()) {
      pollfd wanted{listener_, POLLIN, 0};
      if (::poll(&wanted, 1, 20) > 0) {
        int const fd = ::accept(listener_, nullptr, nullptr);
        if (fd >= 0) {
          ++connections_;
          handlers_.emplace_back([this, fd] { serve(fd); });
        }
      }
    }
  }
  void serve(int fd) {
    std::string pending;
    while (!stop_.load()) {
      pollfd wanted{fd, POLLIN, 0};
      if (::poll(&wanted, 1, 20) <= 0) {
        continue;
      }
      char buffer[256];
      auto const got = ::read(fd, buffer, sizeof(buffer));
      if (got <= 0) {
        break;
      }
      pending.append(buffer, static_cast<std::size_t>(got));
      for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
        std::string const line = pending.substr(0, end);
        pending.erase(0, end + 1);
        {
          std::lock_guard lock{mutex_};
          received_.push_back(line);
        }
        if (line == "*IDN?" && !reply_.empty()) {
          std::string const answer = reply_ + "\n";
          (void)::write(fd, answer.data(), answer.size());
        }
      }
    }
    ::close(fd);
  }

  std::string reply_;
  int listener_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> connections_{0};
  mutable std::mutex mutex_;
  std::vector<std::string> received_;
  std::thread acceptor_;
  std::vector<std::thread> handlers_;
};

DiscoveryContext context_with(std::vector<std::string> configured, std::chrono::milliseconds time = 5000ms) {
  DiscoveryContext context;
  context.configured = std::move(configured);
  context.deadline = std::chrono::steady_clock::now() + time;
  return context;
}

// ---- pure functions ----

TEST(Fsh, TheFshModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_FSH);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ((*library)->driver().name(), "fsh");
  EXPECT_TRUE((*library)->driver().discover(DiscoveryContext{}).empty()); // an empty context touches no network
}

TEST(Fsh, AnFshAddressIsParsedOrRejected) {
  auto const plain = parse_fsh_locator("h");
  ASSERT_TRUE(plain.has_value());
  EXPECT_EQ(plain->host, "h");
  EXPECT_EQ(plain->port, 5555);
  auto const with_port = parse_fsh_locator("h:6000");
  ASSERT_TRUE(with_port.has_value());
  EXPECT_EQ(with_port->port, 6000);
  for (auto const *bad : {"", "h:", "h:x", "h:0", "h:65536", "a:b:c", "fsh:h?speed=2"}) {
    auto const parsed = parse_fsh_locator(bad);
    ASSERT_FALSE(parsed.has_value()) << bad;
    EXPECT_EQ(parsed.error().code, Code::invalid_argument) << bad;
  }
  EXPECT_EQ(parse_fsh_locator("h:65535")->port, 65535);
}

TEST(Fsh, AnIdnReplyIsAnFshOnlyForTheFourModels) {
  EXPECT_TRUE(is_fsh_idn(bench_idn));
  for (auto const *model : {"FSH4", "FSH8", "FSH13"}) {
    EXPECT_TRUE(is_fsh_idn(std::string{"Rohde&Schwarz,"} + model + ",1,V1")) << model;
  }
  EXPECT_FALSE(is_fsh_idn(keysight_idn));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH20,1"));
  EXPECT_FALSE(is_fsh_idn("Rohde&Schwarz,FSH5,1,V1"));
}

// The catalog reply of the bench FSH (2026-12-11): two disk numbers, then 9 fields per file; one name holds a space.
std::string const bench_catalog_reply =
    "8269824,7643136,BBHA9120,pritrd,8421,2023,07,25,13,14,48,"
    "HA-Z350 700-4000,pritrd,7069,2023,07,25,13,14,48,"
    "FSH-Z38,sectrd,214,2023,07,25,13,14,48,"
    "RFEX_Dummy,isotrd,251,2023,07,25,13,14,48";

// The file names of one extension of a parsed catalog, as the `.select` choice ids of fsh.md §4.
std::vector<std::string> ids_of(std::vector<FshTransducerFile> const &files, std::string_view extension) {
  std::vector<std::string> out;
  for (auto const &f : files) {
    if (f.extension == extension) {
      out.push_back(f.name + "." + std::string{f.extension});
    }
  }
  return out;
}

TEST(Fsh, FshRepliesOfAnotherShapeAreDeviceErrors) {
  std::string const example =
      "1000000000.000000;10000000.000000;100000.000000;0;1000.000000;0;RMS;WRIT;1;-40;0.000000;10.000000;0;0;0.250000;1;IMM;NEG;50."
      "000000;INT;100.000000;DBM";
  auto const good = parse_fsh_settings(example);
  ASSERT_TRUE(good.has_value());
  EXPECT_DOUBLE_EQ(good->center_hz, 1e9);
  EXPECT_EQ(good->detector, "RMS");
  EXPECT_TRUE(good->sweep_time_auto);
  EXPECT_DOUBLE_EQ(good->display_range_db, 100); // field 21
  EXPECT_EQ(good->unit, "DBM");                  // field 22
  auto const cut = example.substr(0, example.rfind(';')); // 21 fields: the unit joined away
  std::string wrong_number = example;
  wrong_number.replace(0, 1, "x");
  std::string wrong_detector = example;
  wrong_detector.replace(wrong_detector.find("RMS"), 3, "XYZ");
  std::string wrong_range = example;
  wrong_range.replace(wrong_range.rfind(';', example.rfind(';') - 1) + 1, 3, "x");
  std::string wrong_unit = example;
  wrong_unit.replace(wrong_unit.rfind(';') + 1, 3, "XYZ");
  for (auto const &reply : {cut, wrong_number, wrong_detector, wrong_range, wrong_unit}) {
    auto const parsed = parse_fsh_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  std::string short_trace;
  for (int i = 0; i < 630; ++i) {
    short_trace += (i == 0 ? "-90.5" : ",-90.5");
  }
  auto const trace = parse_fsh_trace(short_trace);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().code, Code::device_error);
  EXPECT_TRUE(parse_fsh_trace(short_trace + ",-90.5").has_value());
  auto const charge = parse_fsh_charge("150");
  ASSERT_FALSE(charge.has_value());
  EXPECT_EQ(charge.error().code, Code::device_error);
  EXPECT_FALSE(parse_fsh_charge("99.1e+36").value().has_value()); // no battery
  EXPECT_DOUBLE_EQ(*parse_fsh_charge("57.5").value(), 57.5);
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
  auto const poll = parse_fsh_poll("1024;4;-30;100;DBUV"); // the continuous status poll of §2d step 1
  ASSERT_TRUE(poll.has_value());
  EXPECT_TRUE(poll->flags.uncalibrated);
  EXPECT_TRUE(poll->flags.overload);
  EXPECT_DOUBLE_EQ(poll->ref_level, -30);
  EXPECT_DOUBLE_EQ(poll->display_range_db, 100);
  EXPECT_EQ(poll->unit, "DBUV");
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100").has_value());     // four fields
  EXPECT_FALSE(parse_fsh_poll("1024;4;x;100;DBUV").has_value());  // no number in field 3
  EXPECT_FALSE(parse_fsh_poll("1024;4;-30;100;XYZ").has_value()); // no unit in field 5
  std::string real32 = "#42524";
  real32.append(2524, static_cast<char>(0xC2));
  real32 += '\n';
  ASSERT_EQ(real32.size(), 2531u);
  auto const real32_ok = parse_fsh_real32_trace(real32);
  ASSERT_TRUE(real32_ok.has_value());
  EXPECT_EQ(real32_ok->size(), 631u);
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
  // fsh.md §5: the transducer catalog parses to its files; a one-field reply, a field count after the disk
  // numbers that is no multiple of nine and a non-number size are device errors.
  auto const catalog = parse_fsh_transducer_catalog(bench_catalog_reply);
  ASSERT_TRUE(catalog.has_value());
  EXPECT_EQ(catalog->size(), 4u);
  EXPECT_EQ((*catalog)[1].name, "HA-Z350 700-4000");
  EXPECT_EQ((*catalog)[1].extension, "pritrd");
  EXPECT_EQ((*catalog)[3].extension, "isotrd");
  for (auto const &bad : {std::string{"8269824"}, std::string{"1,2,3,pritrd,4,2023,07,25,13,14"},
                          std::string{"1,2,pritrd,4,x,2023,07,25,13,14"}}) {
    auto const parsed = parse_fsh_transducer_catalog(bad);
    ASSERT_FALSE(parsed.has_value()) << bad;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
}

// ---- discovery ----

TEST(Fsh, AnFshAtAConfiguredAddressIsDiscovered) {
  Loopback server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(server.port())}));
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].address, "fsh:127.0.0.1:" + std::to_string(server.port()));
  EXPECT_EQ(found[0].label, "R&S FSH20");
  EXPECT_EQ(found[0].serial, "120655/030");
  EXPECT_FALSE(found[0].in_use);
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.received(), std::vector<std::string>{"*IDN?"});

  Loopback second{bench_idn};
  auto const p = std::to_string(second.port());
  auto const twice = driver.discover(context_with({"fsh:LOCALHOST:" + p, "fsh:localhost:" + p}));
  ASSERT_EQ(twice.size(), 1u);
  EXPECT_EQ(twice[0].address, "fsh:LOCALHOST:" + p); // the first spelling
  EXPECT_EQ(second.connections(), 1);
}

TEST(Fsh, AConfiguredAddressThatIsNoFshOrSilentIsNotListed) {
  FshDriver driver;
  Loopback keysight{keysight_idn};
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(keysight.port())})).empty());

  std::uint16_t closed_port = 0; // a port nobody listens on
  {
    Loopback temporary{""};
    closed_port = temporary.port();
  }
  EXPECT_TRUE(driver.discover(context_with({"fsh:127.0.0.1:" + std::to_string(closed_port)})).empty());

  Loopback silent{""};
  auto const start = std::chrono::steady_clock::now();
  auto const context = context_with({"fsh:127.0.0.1:" + std::to_string(silent.port())}, 1000ms);
  EXPECT_TRUE(driver.discover(context).empty());
  EXPECT_LE(std::chrono::steady_clock::now(), context.deadline + 200ms);
  EXPECT_GE(seconds_since(start), 0.9);
}

TEST(Fsh, AnOpenFshIsListedInUseWithoutConnecting) {
  Loopback server{bench_idn};
  FshDriver driver;
  auto const address = "fsh:127.0.0.1:" + std::to_string(server.port());
  auto context = context_with({address});
  context.open = {address};
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_TRUE(found[0].in_use);
  EXPECT_EQ(found[0].label, "R&S FSH");
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, DiscoveryTouchesNoOtherPluginsAddress) {
  Loopback server{bench_idn};
  FshDriver driver;
  auto const found = driver.discover(
      context_with({"tinysa:/dev/x", "sim:analyzer", "tinysa:127.0.0.1:" + std::to_string(server.port())}));
  EXPECT_TRUE(found.empty());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(server.connections(), 0);
}

TEST(Fsh, AnFshOnUsbIsListedWithoutConnecting) {
  FshDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 1s;
  context.usb = {transport::UsbDevice{0x0aad, 0x0001, "", "FSH20", "Rohde & Schwarz"}};
  auto found = driver.discover(context);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].address, "fsh:172.16.10.10");
  EXPECT_EQ(found[0].label, "R&S FSH20 on USB");
  EXPECT_FALSE(found[0].in_use);
  context.open = {"fsh:172.16.10.10"};
  EXPECT_TRUE(driver.discover(context).at(0).in_use);
  context.open.clear();
  context.usb = {transport::UsbDevice{0x0483, 0x0001, "", "FSH20", ""}, transport::UsbDevice{0x0aad, 0x0001, "", "FSH5", ""}};
  EXPECT_TRUE(driver.discover(context).empty());
}

TEST(Fsh, AnotherInstrumentFailsOpen) {
  Loopback server{keysight_idn};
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

// ---- recorded sessions: open ----

TEST(FshTrace, ATraceHostSeesEveryExchange) {
  auto const lines = open_logging("AFshOpens", Level::trace);
  EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [](std::string const &line) { return line.starts_with("> "); }));
  EXPECT_TRUE(std::any_of(lines.begin(), lines.end(), [](std::string const &line) { return line.starts_with("< "); }));
}

TEST(FshTrace, AHostBelowTraceSeesNoExchange) {
  auto const lines = open_logging("AFshOpens", Level::debug);
  EXPECT_FALSE(std::any_of(lines.begin(), lines.end(), &is_traffic)) << "the plugin built a trace line it need not";
}

TEST(Fsh, AnFshOpens) {
  FshOptions options;
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  EXPECT_EQ(session.device().schema().device_label, "R&S FSH20 (V3.50)");
  auto const values = session.read();
  EXPECT_EQ(std::get<std::string>(*find(values, "options")), "K40,K42,K43,K15,K16");
  EXPECT_EQ(std::get<std::string>(*find(values, "mode")), "analyzer");
  EXPECT_TRUE(std::get<bool>(*find(values, "continuous")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "battery_percent"))); // mains
  EXPECT_EQ(std::get<std::string>(*find(values, "power_source")), "mains");
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.access != Access::write) {
      EXPECT_NE(find(values, p.id), nullptr) << "read({}) lacks " << p.id;
    }
  }
  EXPECT_EQ(session.write({{Id{"continuous"}, Value{false}}}).settings_sequence, 1u); // the sequence after open
}

// P5y (device model §4, fsh.md §2b): the open reads the instrument's settings and sends only the classified commands —
// the identity, status and transducer reads, `*CLS` (a stale error-queue entry of another program would fail the first
// checked command, §3), the mode read, and the four the plugin needs: `INIT:CONT OFF` (its single measurement needs
// single sweep mode, and the instrument prints no continuous state to read — INIT:CONT has no query), `FORM ASC` (the
// data format its single measurement reads), `FREQ:MODE SWE` and `TRIG:SOUR IMM` (the domain and the trigger its sweeps
// need). It resets no setting the instrument reports. The replay pins the rest of the open's writes to the recording.
TEST(Fsh, AnFshOpenSendsNoResetCommand) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0); // without the error queries that follow every checked command
  std::vector<std::string> const head{"*IDN?\n",
                                      "*OPT?\n",
                                      "*CLS\n",
                                      "INST?\n",
                                      "INIT:CONT OFF\n",
                                      "FORM ASC\n",
                                      "FREQ:MODE SWE\n",
                                      "TRIG:SOUR IMM\n",
                                      settings_query_text,
                                      "SYST:POW:SOUR?\n",
                                      "SYST:POW:STAT?\n",
                                      "MMEM:CDIR?\n",
                                      "MMEM:CDIR '\\Public\\Transducers'\n",
                                      "MMEM:CAT?\n",
                                      "MMEM:CDIR '\\Public'\n",
                                      "CORR:TRAN1:SEL?\n",
                                      "CORR:TRAN2:SEL?\n"};
  ASSERT_GE(sent.size(), head.size());
  EXPECT_TRUE(std::equal(head.begin(), head.end(), sent.begin()));
}

TEST(Fsh, AnFshOpenedInNetworkModeSwitchesToTheAnalyzer) {
  Session session{"AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const sent = session.log().writes_from(0);
  std::vector<std::string> const head{"*IDN?\n", "*OPT?\n", "*CLS\n", "INST?\n", "SOUR:TG:POW -40\n", "INST SAN\n", "INST?\n", "INST?\n", "INST?\n"};
  ASSERT_GE(sent.size(), head.size() + 3);
  EXPECT_TRUE(std::equal(head.begin(), head.end(), sent.begin()));
  auto const entries = session.log().entries();
  auto const san_at = std::ranges::find_if(entries, [](Entry const &e) { return e.write && e.data == "INST SAN\n"; });
  ASSERT_NE(san_at, entries.end());
  EXPECT_EQ((san_at - 2)->data, "SYST:ERR?\n"); // the checked SOUR:TG:POW before the switch, and its queue reply
  auto const last_poll = std::ranges::find_if(entries.rbegin(), entries.rend(), [](Entry const &e) { return e.write && e.data == "INST?\n"; });
  ASSERT_NE(last_poll, entries.rend());
  auto const after = last_poll.base(); // the entry after the last poll
  EXPECT_EQ(after->data, "SAN\n");
  EXPECT_EQ((after + 1)->data, "*CLS\n");
  EXPECT_EQ(session.sink().busy_count(), 1u);
  EXPECT_GE(session.sink().not_busy_count(), 1u);
  EXPECT_EQ(session.device().schema().device_label, "R&S FSH20 (V3.50)");
  auto const mode = session.read({Id{"mode"}});
  EXPECT_EQ(std::get<std::string>(mode.at(0).second), "analyzer");
}

TEST(Fsh, AnFshThatStaysInTheNetworkModeFailsOpen) {
  FshOptions options = Session::default_options();
  options.mode_switch_limit = 50ms;
  auto const start = std::chrono::steady_clock::now();
  Session session{"AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen", options};
  EXPECT_LT(seconds_since(start), 0.5);
  ASSERT_FALSE(session.ok());
  EXPECT_EQ(session.code(), Code::timeout);
  EXPECT_NE(session.message().find("the FSH did not enter the mode SAN in time"), std::string::npos) << session.message();
  EXPECT_GE(session.sink().not_busy_count(), 1u);

  // close at the first stop check after INST SAN: the open ends at once
  auto log = std::make_shared<SpyLog>();
  TestSink sink{log};
  sink.stop_after("INST SAN\n", 1, StopReason::close);
  auto replayed = transport::replay(recording("AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen"));
  ASSERT_TRUE(replayed.has_value());
  QuietHost host;
  auto const begin = std::chrono::steady_clock::now();
  auto const opened = open_fsh(std::make_unique<SpyStream>(std::move(*replayed), log), host, sink, Session::default_options());
  EXPECT_LT(seconds_since(begin), 0.05);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::cancelled);
  EXPECT_GE(sink.not_busy_count(), 1u);
}

// ---- recorded sessions: writes ----

struct Step {
  char const *what;
  std::vector<std::pair<Outcome, Value>> results;
  std::vector<std::string> changed;
  Values changes; // filled in from the writes below
};

// The writes of AFshReadsBackEverySetting after its standard write, and what the FSH answered to each.
std::vector<Step> read_back_steps() {
  auto const real = [](char const *id, double v) { return Values{{Id{id}, Value{v}}}; };
  auto const flag = [](char const *id, bool v) { return Values{{Id{id}, Value{v}}}; };
  auto const text = [](char const *id, char const *v) { return Values{{Id{id}, Value{std::string{v}}}}; };
  std::vector<Values> changes{
      real("sweep.center", 433.5e6), real("sweep.span", 4e6), real("sweep.start", 433e6), real("sweep.stop", 435e6),
      real("rbw", 30e3), real("rbw", 4e3), flag("rbw.auto", true), real("rbw", 100e3), flag("rbw.auto", false),
      real("vbw", 10e3), flag("vbw.auto", true), flag("vbw.auto", false),
      real("ref_level", -30), real("ref_level.offset", 3), real("ref_level.offset", 0),
      real("attenuation", 10), real("attenuation", 7), flag("attenuation.auto", true), real("attenuation", 10), flag("attenuation.auto", false),
      flag("preamp", true), real("attenuation", 40), flag("preamp", false),
      real("sweep_time", 0.0001), real("sweep_time", 0.001), real("sweep_time", 0.01), real("sweep_time", 0.5), flag("sweep_time.auto", true)};
  for (char const *detector : {"auto_peak", "peak", "neg_peak", "sample", "rms"}) {
    changes.push_back(text("detector", detector));
  }
  for (char const *mode : {"clear_write", "max_hold", "min_hold", "average"}) {
    changes.push_back(text("detector", "neg_peak"));
    changes.push_back(text("trace[1].mode", mode));
  }
  changes.push_back(Values{{Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  changes.push_back(flag("continuous", false));
  changes.push_back(flag("continuous", true));
  changes.push_back(text("mode", "analyzer"));
  changes.push_back(Values{{Id{"sweep.center"}, Value{433.92e6}}, {Id{"sweep.span"}, Value{30e9}}});
  // what, results, changed ids: from the hardware log of the recorded run
  std::vector<Step> steps{
      {"center", {{Outcome::applied, Value{433500000.0}}}, {"sweep.start", "sweep.stop", "sweep.center"}, {}},
      {"span", {{Outcome::applied, Value{4e+06}}}, {"sweep.start", "sweep.stop", "sweep.span", "sweep_time"}, {}},
      {"start", {{Outcome::applied, Value{4.33e+08}}}, {"sweep.start", "sweep.center", "sweep.span", "sweep_time"}, {}},
      {"stop", {{Outcome::applied, Value{4.35e+08}}}, {"sweep.stop", "sweep.center", "sweep.span"}, {}},
      {"rbw 30 kHz", {{Outcome::applied, Value{30000.0}}}, {}, {}},
      {"rbw 4 kHz", {{Outcome::coerced, Value{3000.0}}}, {"rbw", "vbw", "sweep_time"}, {}},
      {"rbw.auto true", {{Outcome::applied, Value{true}}}, {"rbw", "rbw.auto", "vbw", "sweep_time"}, {}},
      {"rbw 100 kHz with rbw.auto on", {{Outcome::applied, Value{1e+05}}}, {"rbw", "rbw.auto", "vbw"}, {}},
      {"rbw.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"vbw 10 kHz", {{Outcome::applied, Value{10000.0}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto true", {{Outcome::applied, Value{true}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto false", {{Outcome::applied, Value{false}}}, {"vbw.auto"}, {}},
      {"ref_level -30", {{Outcome::applied, Value{-30.0}}}, {}, {}},
      {"offset 3", {{Outcome::applied, Value{3.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"offset 0", {{Outcome::applied, Value{0.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"attenuation 10", {{Outcome::applied, Value{10.0}}}, {}, {}},
      {"attenuation 7", {{Outcome::coerced, Value{5.0}}}, {"attenuation"}, {}},
      {"attenuation.auto true", {{Outcome::applied, Value{true}}}, {"attenuation", "attenuation.auto"}, {}},
      {"attenuation 10 with auto on", {{Outcome::applied, Value{10.0}}}, {"attenuation", "attenuation.auto"}, {}},
      {"attenuation.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"preamp true", {{Outcome::applied, Value{true}}}, {"preamp"}, {}},
      {"attenuation 40 with preamp", {{Outcome::applied, Value{40.0}}}, {"attenuation"}, {}},
      {"preamp false", {{Outcome::applied, Value{false}}}, {"preamp"}, {}},
      {"sweep_time 0.0001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.01", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.5", {{Outcome::applied, Value{0.5}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"sweep_time.auto true", {{Outcome::applied, Value{true}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"auto_peak", {{Outcome::applied, Value{std::string{"auto_peak"}}}}, {"detector"}, {}},
      {"peak", {{Outcome::applied, Value{std::string{"peak"}}}}, {"detector"}, {}},
      {"neg_peak", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"sample", {{Outcome::applied, Value{std::string{"sample"}}}}, {"detector"}, {}},
      {"rms", {{Outcome::applied, Value{std::string{"rms"}}}}, {"detector"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"clear_write", {{Outcome::applied, Value{std::string{"clear_write"}}}}, {}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"max_hold", {{Outcome::applied, Value{std::string{"max_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"min_hold", {{Outcome::applied, Value{std::string{"min_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"average", {{Outcome::applied, Value{std::string{"average"}}}}, {"trace[1].mode"}, {}},
      {"count 4", {{Outcome::applied, Value{std::int64_t{4}}}}, {"trace[1].average_count"}, {}},
      {"continuous false", {{Outcome::applied, Value{false}}}, {"continuous"}, {}},
      {"continuous true", {{Outcome::applied, Value{true}}}, {"continuous"}, {}},
      {"mode analyzer", {{Outcome::applied, Value{std::string{"analyzer"}}}}, {}, {}},
      {"center 433.92 MHz, span 30 GHz", {{Outcome::applied, Value{433920000.0}}, {Outcome::rejected, Value{}}}, {"sweep.start", "sweep.stop", "sweep.center"}, {}},
  };
  EXPECT_EQ(changes.size(), steps.size());
  for (std::size_t i = 0; i < steps.size() && i < changes.size(); ++i) {
    steps[i].changes = changes[i];
  }
  return steps;
}

// Replays AFshReadsBackEverySetting: open, the standard write, then every step; returns each step's report and the sequence before it.
struct ReadBack {
  std::vector<WriteReport> reports;
  std::vector<std::uint64_t> before;
  std::vector<Step> steps;
};

ReadBack replay_read_back() {
  Session session{"AFshReadsBackEverySetting"};
  ReadBack out;
  if (!session.ok()) {
    ADD_FAILURE() << session.message();
    return out;
  }
  auto last = session.write(standard_write());
  out.steps = read_back_steps();
  for (Step const &step : out.steps) {
    out.before.push_back(last.settings_sequence);
    last = session.write(step.changes);
    out.reports.push_back(last);
  }
  return out;
}

TEST(Fsh, AnFshWritesAndReadsBackEverySetting) {
  auto const run = replay_read_back();
  ASSERT_EQ(run.reports.size(), run.steps.size());
  for (std::size_t i = 0; i < run.steps.size(); ++i) {
    auto const &step = run.steps[i];
    auto const &report = run.reports[i];
    ASSERT_EQ(report.results.size(), step.results.size()) << step.what;
    for (std::size_t r = 0; r < step.results.size(); ++r) {
      EXPECT_EQ(report.results[r].id, step.changes[r].first) << step.what;
      EXPECT_EQ(report.results[r].outcome, step.results[r].first) << step.what;
      if (step.results[r].first != Outcome::rejected) {
        EXPECT_TRUE(value_equals(report.results[r].value, step.results[r].second)) << step.what << ": " << report.results[r].id;
      }
    }
    std::vector<std::string> changed;
    for (auto const &[id, value] : report.changed) {
      changed.push_back(id);
    }
    EXPECT_EQ(changed, step.changed) << step.what;
    bool const shaping = std::ranges::any_of(step.changes, [](auto const &c) {
      return c.first != "continuous" && c.first != "mode"; // the display values shape no data (device model §5)
    });
    EXPECT_EQ(report.settings_sequence, run.before[i] + (shaping ? 1 : 0)) << step.what << ": the sequence rises by one per write with a command";
  }
}

TEST(Fsh, AnFshSpanBeyondTheModelIsReportedAsTheFshAnswers) {
  auto const run = replay_read_back();
  ASSERT_FALSE(run.reports.empty());
  auto const &report = run.reports.back();
  ASSERT_EQ(report.results.size(), 2u);
  EXPECT_EQ(report.results[0].id, "sweep.center");
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(report.results[1].id, "sweep.span");
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected); // the FSH refuses 30 GHz and does not clamp it (M2)
  EXPECT_NE(report.results[1].message.find("'FREQ:SPAN 30000000000.000': the instrument reports -222,\"Data out of range;Span[0] out of range.\""),
            std::string::npos)
      << report.results[1].message;
}

TEST(Fsh, AnFshWriteAppliesEntriesInTheDocumentedOrder) {
  Session session{"AFshWritesEverySettingInOneWrite"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read({Id{"unit.power"}}); // the hardware test reads the unit before the write
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM");
  Values changes{{Id{"continuous"}, Value{true}},
                 {Id{"sweep_time.auto"}, Value{true}},
                 {Id{"preamp"}, Value{false}},
                 {Id{"attenuation"}, Value{10.0}},
                 {Id{"attenuation.auto"}, Value{false}},
                 {Id{"ref_level"}, Value{-30.0}},
                 {Id{"ref_level.offset"}, Value{0.0}},
                 {Id{"detector"}, Value{std::string{"rms"}}},
                 {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
                 {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
                 {Id{"vbw"}, Value{10e3}},
                 {Id{"vbw.auto"}, Value{false}},
                 {Id{"rbw"}, Value{30e3}},
                 {Id{"rbw.auto"}, Value{false}},
                 {Id{"sweep.span"}, Value{2e6}},
                 {Id{"sweep.center"}, Value{433.92e6}},
                 {Id{"unit.power"}, Value{std::string{"DBUV"}}},
                 {Id{"mode"}, Value{std::string{"analyzer"}}}};
  auto const first = session.log().size();
  auto const report = session.write(changes);
  std::vector<std::string> const expected{"INST?\n",
                                          "UNIT:POW DBUV\n", // the unit goes before the window and the level (§2c)
                                          "FREQ:SPAN 2000000.000\n",
                                          "FREQ:CENT 433920000.000\n",
                                          "BAND:AUTO OFF\n",
                                          "BAND 30000\n",
                                          "BAND:VID:AUTO OFF\n",
                                          "BAND:VID 10000\n",
                                          "DISP:TRAC:MODE WRIT\n",
                                          "SWE:COUN 1\n",
                                          "DET RMS\n",
                                          "DISP:TRAC:Y:RLEV:OFFS 0\n",
                                          "DISP:TRAC:Y:RLEV -30\n",
                                          "INP:ATT:AUTO OFF\n",
                                          "INP:ATT 10\n",
                                          "INP:GAIN:STAT OFF\n",
                                          "SWE:TIME:AUTO ON\n",
                                          settings_query_text};
  EXPECT_EQ(session.log().writes_from(first), expected);
  ASSERT_EQ(report.results.size(), changes.size());
  for (std::size_t i = 0; i < changes.size(); ++i) {
    EXPECT_EQ(report.results[i].id, changes[i].first);
    EXPECT_NE(report.results[i].outcome, Outcome::rejected) << report.results[i].message;
  }
}

TEST(Fsh, AnFshWriteThePluginRefusesSendsNothing) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  Values changes{{Id{"mode"}, Value{std::string{"network_analyzer"}}},
                 {Id{"options"}, Value{std::string{"x"}}},
                 {Id{"foo"}, Value{1.0}},
                 {Id{"rbw"}, Value{std::string{"x"}}},
                 {Id{"unit.power"}, Value{std::string{"DUVM"}}}, // a field unit is not one of the choices (§4)
                 {Id{"correction.transducer[1].select"}, Value{std::string{"NOPE.pritrd"}}}};
  auto const report = session.write(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  for (auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_FALSE(result.message.empty()) << result.id;
  }
  EXPECT_NE(report.results[0].message.find("only the analyzer mode can be entered (P7a)"), std::string::npos);
  EXPECT_NE(report.results.back().message.find("not a factor the FSH holds"), std::string::npos) << report.results.back().message;
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
  EXPECT_TRUE(report.changed.empty());
  EXPECT_EQ(report.settings_sequence, 1u);
}

// fsh.md §5: the display range writes and reads back as field 21 of the settings query; it shapes no data, so the
// sequence stands (§2c).
TEST(Fsh, AnFshWritesAndReadsBackTheDisplayRange) {
  Session session{"AFshWritesAndReadsBackTheDisplayRange"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"display.range"}});
  ASSERT_TRUE(find(before, "display.range") != nullptr);
  double const range0 = std::get<double>(*find(before, "display.range"));
  auto const first = session.log().size();
  auto const report = session.write({{Id{"display.range"}, Value{50.0}}});
  ASSERT_EQ(report.results.size(), 1u);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0);
  EXPECT_EQ(report.settings_sequence, 1u); // the display range shapes no data: the sequence stands
  EXPECT_EQ(session.log().writes_from(first), (std::vector<std::string>{"DISP:TRAC:Y 50\n", settings_query_text}));
  ASSERT_EQ(report.changed.size(), 1u);
  EXPECT_EQ(report.changed[0].first, Id{"display.range"});
  EXPECT_DOUBLE_EQ(std::get<double>(report.changed[0].second), 50.0);
  auto const after = session.read({Id{"display.range"}}); // the hardware test reads it back before restoring (§5)
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "display.range")), 50.0);
  // What the session read at its start goes back and reads back.
  auto const restore = session.write({{Id{"display.range"}, Value{range0}}});
  ASSERT_EQ(restore.results.size(), 1u);
  EXPECT_EQ(restore.results[0].outcome, Outcome::applied) << restore.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(restore.results[0].value), range0);
  auto const back = session.read({Id{"display.range"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "display.range")), range0);
}

// fsh.md §5 (P5p1): the open reads the unit the instrument holds (field 22 of the settings query) and writes none — the
// replay proves it, for every write must equal the next recorded line.
TEST(Fsh, AnFshReadsTheLevelUnitAtOpen) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write()); // the hardware test's call order: open, standard write, the read
  auto const values = session.read({Id{"unit.power"}});
  ASSERT_TRUE(find(values, "unit.power") != nullptr);
  EXPECT_EQ(std::get<std::string>(*find(values, "unit.power")), "DBM");
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.tag == "spectrum.ref_level") {
      EXPECT_EQ(p.unit, "dBm") << "the schema's ref_level unit is the selected one";
    }
    if (p.tag == "spectrum.level_unit") {
      EXPECT_EQ(p.choices.size(), 5u);
      EXPECT_EQ(p.choices[1].tag_value, "dBµV");
    }
  }
}

// fsh.md §5 (P5p1): a write of the unit applies and reads back, is a schema change with the converted ref_level in
// changed, and the frames carry the selected unit (M11); the DBM frame is the reference the dBµV one follows. The
// calls run in the hardware test's order: standard write, the read, the five unit writes each with a frame.
TEST(Fsh, AnFshWritesTheLevelUnitAndTheSchemaChanges) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const found = session.read({Id{"unit.power"}});
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM"); // the unit the session found

  auto const frame_median = [](Frame const &frame) {
    EXPECT_EQ(frame.channels.size(), 1u);
    auto levels = std::get<std::vector<float>>(frame.channels[0].data);
    std::ranges::sort(levels);
    return static_cast<double>(levels[315]);
  };
  auto watch = [&]() -> Frame {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    auto frames = sink.frames();
    if (frames.size() != 1u) {
      ADD_FAILURE() << "the watch delivered " << frames.size() << " frames, not 1";
      return Frame{};
    }
    return frames[0];
  };

  auto const dbm_report = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the unit it holds
  ASSERT_EQ(dbm_report.results.size(), 1u);
  EXPECT_EQ(dbm_report.results[0].outcome, Outcome::applied) << dbm_report.results[0].message;
  EXPECT_FALSE(dbm_report.schema_changed) << "a write to the unit the instrument holds changes no schema";
  EXPECT_EQ(dbm_report.settings_sequence, 3u) << "the write sent a command for a shapes_data parameter (§2c): open 1, the standard write 2, this 3";
  auto const dbm_frame = watch();
  ASSERT_EQ(dbm_frame.channels.size(), 1u) << "the watch delivered no usable frame";
  EXPECT_EQ(dbm_frame.channels[0].unit, "dBm");
  double const dbm_median = frame_median(dbm_frame);

  auto const report = session.write({{Id{"unit.power"}, Value{std::string{"DBUV"}}}});
  ASSERT_EQ(report.results.size(), 1u);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::string>(report.results[0].value), "DBUV");
  EXPECT_TRUE(report.schema_changed) << "a unit write is a schema change (device model §5 Units)";
  EXPECT_NE(find(report.changed, "unit.power"), nullptr);
  ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level (M11)";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "ref_level")), 76.99); // −30 dBm + 106.99
  EXPECT_EQ(report.settings_sequence, 4u) << "the DBUV write is the fourth shaping command (§2c)";
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.tag == "spectrum.ref_level") {
      EXPECT_EQ(p.unit, "dBµV");
      ASSERT_EQ(p.ranges.size(), 1u);
      EXPECT_NEAR(p.ranges[0].min, -13.01, 1e-9); // the range follows the unit: −120 dBm + 106.99 (fsh.md §4)
      EXPECT_NEAR(p.ranges[0].max, 136.99, 1e-9); // 30 dBm + 106.99
    }
  }

  auto const dbuv_frame = watch();
  ASSERT_EQ(dbuv_frame.channels.size(), 1u) << "the watch delivered no usable frame";
  EXPECT_EQ(dbuv_frame.channels[0].unit, "dBµV");
  EXPECT_EQ(std::get<std::string>(*find(dbuv_frame.provenance, "unit.power")), "DBUV");
  EXPECT_EQ(dbuv_frame.settings_sequence, report.settings_sequence);
  EXPECT_NEAR(frame_median(dbuv_frame), dbm_median + 106.99, 3.0) << "the trace comes in the selected unit";

  // The range keeps following the unit (fsh.md §4). The DBMV write only keeps the replay in the recording's order;
  // in V the limits are the linear conversion of the −120 and 30 dBm ends.
  auto const dbmv_report = session.write({{Id{"unit.power"}, Value{std::string{"DBMV"}}}});
  ASSERT_EQ(dbmv_report.results.size(), 1u);
  EXPECT_EQ(dbmv_report.results[0].outcome, Outcome::applied) << dbmv_report.results[0].message;
  auto const dbmv_frame = watch();
  ASSERT_EQ(dbmv_frame.channels.size(), 1u) << "the watch delivered no usable frame";
  EXPECT_EQ(dbmv_frame.channels[0].unit, "dBmV");

  auto const v_report = session.write({{Id{"unit.power"}, Value{std::string{"V"}}}});
  ASSERT_EQ(v_report.results.size(), 1u);
  EXPECT_EQ(v_report.results[0].outcome, Outcome::applied) << v_report.results[0].message;
  auto const v_frame = watch();
  ASSERT_EQ(v_frame.channels.size(), 1u) << "the watch delivered no usable frame";
  EXPECT_EQ(v_frame.channels[0].unit, "V");
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.tag == "spectrum.ref_level") {
      EXPECT_EQ(p.unit, "V");
      ASSERT_EQ(p.ranges.size(), 1u);
      EXPECT_NEAR(p.ranges[0].min, 2.2361452e-7, 1e-10); // 10^((−120 − 13.01)/20) V at 50 Ω
      EXPECT_NEAR(p.ranges[0].max, 7.071312, 1e-6);      // 10^((30 − 13.01)/20) V
    }
  }
}

// fsh.md §5 (P5p2): the open reads the transducer catalog and the state in its order (§2b step 6), and the targeted
// read of the six ids queries the state only — no MMEM in its writes. The refresh's own re-read of the catalog is
// AnFshFullReadReReadsTheTransducerCatalog below.
TEST(Fsh, AnFshTransducerCatalogIsReadAtOpen) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<std::string> const open_head{"*IDN?\n", "*OPT?\n", "*CLS\n", "INST?\n", "INIT:CONT OFF\n", "FORM ASC\n",
                                           "FREQ:MODE SWE\n", "TRIG:SOUR IMM\n", settings_query_text, "SYST:POW:SOUR?\n",
                                           "SYST:POW:STAT?\n", "MMEM:CDIR?\n", "MMEM:CDIR '\\Public\\Transducers'\n", "MMEM:CAT?\n",
                                           "MMEM:CDIR '\\Public'\n", "CORR:TRAN1:SEL?\n", "CORR:TRAN2:SEL?\n",
                                           "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n"};
  auto const sent = session.log().writes_from(0);
  ASSERT_GE(sent.size(), open_head.size());
  EXPECT_TRUE(std::equal(open_head.begin(), open_head.end(), sent.begin())) << "the open sent the §2b step-6 read out of its order";
  // The recording's own catalog (83 pritrd, 4 sectrd, 5 isotrd), taken from its MMEM:CAT? reply.
  std::string const catalog_reply = [&] {
    auto const &entries = session.log().entries();
    for (std::size_t i = 1; i < entries.size(); ++i) {
      if (!entries[i].write && entries[i - 1].write && entries[i - 1].data == "MMEM:CAT?\n") {
        return entries[i].data;
      }
    }
    ADD_FAILURE() << "the open never read the catalog";
    return std::string{};
  }();
  auto const catalog = parse_fsh_transducer_catalog(catalog_reply).value();
  auto const primaries = ids_of(catalog, "pritrd");
  auto const secondaries = ids_of(catalog, "sectrd");
  auto const check = [&](std::string_view number, std::vector<std::string> const &expected) {
    auto const choices = parameter_of(session.device().schema(), "correction.transducer[" + std::string{number} + "].select").choices;
    ASSERT_EQ(choices.size(), expected.size());
    EXPECT_NE(std::ranges::find(choices, expected[0], &Choice::id), choices.end()) << expected[0] << " is not a choice";
    EXPECT_EQ(std::ranges::find(choices, std::string{"FSH-Z38.sectrd"}, &Choice::id) == choices.end(), number == "1")
        << "the lists mix the extensions";
    for (auto const &choice : choices) {
      EXPECT_EQ(choice.id, choice.label + "." + (number == "1" ? "pritrd" : "sectrd")) << "the label is not the file name";
      EXPECT_TRUE(choice.id.ends_with("pritrd") == (number == "1")) << "the list holds the other extension: " << choice.id;
      EXPECT_TRUE(choice.id != "RFEX_Dummy.isotrd") << "the list holds an isotrd: " << choice.id;
    }
  };
  check("1", primaries);
  check("2", secondaries);
  auto const mark = session.log().size();
  auto const targeted = session.read(transducer_ids); // the targeted read: the state queries only, no new catalog
  auto const targeted_sent = session.log().writes_from(mark);
  std::vector<std::string> const targeted_expected{"CORR:TRAN1:SEL?\n", "CORR:TRAN2:SEL?\n",
                                                   "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n"};
  EXPECT_EQ(targeted_sent, targeted_expected);
  EXPECT_TRUE(std::ranges::none_of(targeted_sent, [](std::string const &w) { return w.starts_with("MMEM"); }));
  for (auto const &id : transducer_ids) {
    EXPECT_NE(find(targeted, id), nullptr) << "the targeted read lacks " << id;
  }
}

// fsh.md §2c (P5p2-r1): the read of every id re-reads the catalog and the state in the §2b step-6 order, and the
// selection is matched against the catalog that read got. The recording's edit (e) drops HE200A-500-3000 from the
// refresh's MMEM:CAT? reply: the refresh then reports the label as the device answered it (§3), where the open's
// catalog names the file and a read gives HE200A-500-3000.pritrd.
TEST(Fsh, AnFshFullReadReReadsTheTransducerCatalog) {
  Session session{"AFshOpens.catalogchange"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const values = session.read();
  std::vector<std::string> const expected{"INST?\n",
                                          settings_query_text,
                                          "SYST:POW:SOUR?\n",
                                          "SYST:POW:STAT?\n",
                                          "MMEM:CDIR?\n",
                                          "MMEM:CDIR '\\Public\\Transducers'\n",
                                          "MMEM:CAT?\n",
                                          "MMEM:CDIR '\\Public'\n",
                                          "CORR:TRAN1:SEL?\n",
                                          "CORR:TRAN2:SEL?\n",
                                          "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?\n"};
  EXPECT_EQ(session.log().writes_from(mark), expected);
  for (auto const &id : transducer_ids) {
    EXPECT_NE(find(values, id), nullptr) << "the full read lacks " << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[1].select")), "HE200A-500-3000")
      << "the selection was matched against the catalog the open read, not the one the refresh read";
  EXPECT_EQ(std::get<std::string>(*find(values, "correction.transducer[2].select")), "FSH-Z38.sectrd");
}

// fsh.md §5 (P5p2): with both SEL? replies "" the open sent no state queries, the values carry no selection, and a
// .state write is rejected and sends nothing (§2c, §3).
TEST(Fsh, AnFshOpensWithNothingSelectedSendsNoStateQueries) {
  Session session{"AFshOpens.notransducers"};
  ASSERT_TRUE(session.ok()) << session.message();
  for (auto const &w : session.log().writes_from(0)) {
    EXPECT_TRUE(w.find("CORR:TRAN1:STAT") == std::string::npos && w.find("CORR:TRAN2:STAT") == std::string::npos
                && w.find("CORR:TRAN1:UNIT") == std::string::npos && w.find("CORR:TRAN2:UNIT") == std::string::npos)
        << "a state query went out while nothing is selected: " << w;
  }
  auto const values = session.read();
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[1].state")));
  EXPECT_FALSE(std::get<bool>(*find(values, "correction.transducer[2].state")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].select")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[1].unit")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "correction.transducer[2].unit")));
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"correction.transducer[1].state"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 1u);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected) << report.results[0].message;
  EXPECT_NE(report.results[0].message.find("no factor is selected"), std::string::npos) << report.results[0].message;
  EXPECT_EQ(session.log().size(), mark) << "the rejected write sent or read something";
}

// fsh.md §5 (P5p2): the hardware test's calls on the transducers: found values, the .select write, the combined
// write (SEL → ON → UNIT:POW DUVM), the frame in the factor's unit, the state off, the secondary, the restore.
TEST(Fsh, AFshSelectsATransducerFactorAndSwitchesItOn) {
  Session session{"AFshSelectsAndSwitchesATransducerFactor"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read(transducer_ids);
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[1].state"))) << "the found factors are selected but off";
  EXPECT_FALSE(std::get<bool>(*find(found, "correction.transducer[2].state"))) << "the found factors are selected but off";
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(found, "correction.transducer[2].unit")), "DB");
  session.write(standard_write());
  auto const level = session.read({Id{"ref_level"}, Id{"unit.power"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(level, "ref_level")), -30.0);
  EXPECT_EQ(std::get<std::string>(*find(level, "unit.power")), "DBM");

  // The selection write: applied, the written file name read back, no schema change (the axis stands).
  auto const select_mark = session.log().size();
  auto const sel_report = session.write({{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(sel_report.results.size(), 1u);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(std::get<std::string>(sel_report.results[0].value), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(sel_report.schema_changed);
  std::vector<std::string> const select_expected{"CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n",
                                                 "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n", settings_query_text};
  EXPECT_EQ(session.log().writes_from(select_mark), select_expected);

  // The combined write, the reverse of the §2c order: SEL before ON before UNIT:POW DUVM.
  auto const combo_mark = session.log().size();
  auto const combo = session.write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                                    {Id{"correction.transducer[1].state"}, Value{true}},
                                    {Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}}});
  ASSERT_EQ(combo.results.size(), 3u);
  for (auto const &r : combo.results) {
    EXPECT_EQ(r.outcome, Outcome::applied) << r.id << ": " << r.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level (M14)";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(combo.changed, "ref_level")), 107.5);
  EXPECT_EQ(std::get<std::string>(*find(combo.changed, "unit.power")), "DUVM");
  auto const combo_sent = session.log().writes_from(combo_mark);
  ASSERT_GE(combo_sent.size(), 5u);
  EXPECT_EQ(combo_sent[0], "CORR:TRAN1:SEL 'HE200A-500-3000.pritrd'\n");
  EXPECT_EQ(combo_sent[1], "CORR:TRAN1 ON\n");
  EXPECT_EQ(combo_sent[2], "UNIT:POW DUVM\n");
  EXPECT_EQ(combo_sent[3], "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?\n");
  EXPECT_EQ(combo_sent[4], settings_query_text);
  auto const unit_after = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_after, "unit.power")), "DUVM") << "the factor moved the axis (M14)";
  auto const unit_choices = parameter_of(session.device().schema(), "unit.power").choices;
  ASSERT_EQ(unit_choices.size(), 3u);
  EXPECT_EQ(unit_choices[0].id, "DUVM");
  EXPECT_EQ(unit_choices[1].id, "V_M");
  EXPECT_EQ(unit_choices[2].id, "W_M2");
  auto const level_parameter = parameter_of(session.device().schema(), "ref_level");
  EXPECT_EQ(level_parameter.unit, "dBµV/m");
  EXPECT_TRUE(level_parameter.ranges.empty()) << "the field units have no range (fsh.md §4)";

  // One continuous frame whose channel unit is dBµV/m and whose provenance carries the six transducer ids.
  auto frame_sink = session.fresh_sink();
  frame_sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(frame_sink).has_value());
  auto const frames = frame_sink.frames();
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].channels[0].unit, "dBµV/m");
  for (auto const &id : transducer_ids) {
    EXPECT_NE(find(frames[0].provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  auto const off_mark = session.log().size();
  auto const off = session.write({{Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(off.results.size(), 1u);
  EXPECT_EQ(off.results[0].outcome, Outcome::applied) << off.results[0].message;
  EXPECT_TRUE(off.schema_changed) << "turning the factor off reverts the axis to DBM — the instrument drops the correction (Units rule)";
  std::vector<std::string> const off_expected{"CORR:TRAN1 OFF\n", "CORR:TRAN1:STAT?\n", settings_query_text};
  EXPECT_EQ(session.log().writes_from(off_mark), off_expected);
  auto const five_choices = parameter_of(session.device().schema(), "unit.power").choices;
  EXPECT_EQ(five_choices.size(), 5u);
  EXPECT_EQ(std::get<std::string>(*find(off.changed, "unit.power")), "DBM");
  auto const unit_back = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_back, "unit.power")), "DBM") << "the factor off restores the axis";

  // The secondary FSH-Z38: select, on, off; the axis stays.
  auto const second_select = session.write({{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}}});
  ASSERT_EQ(second_select.results.size(), 1u);
  EXPECT_EQ(second_select.results[0].outcome, Outcome::applied) << second_select.results[0].message;
  EXPECT_EQ(std::get<std::string>(second_select.results[0].value), "FSH-Z38.sectrd");
  auto const second_on = session.write({{Id{"correction.transducer[2].state"}, Value{true}}});
  ASSERT_EQ(second_on.results.size(), 1u);
  EXPECT_EQ(second_on.results[0].outcome, Outcome::applied) << second_on.results[0].message;
  auto const unit_mid = session.read({Id{"unit.power"}});
  EXPECT_EQ(std::get<std::string>(*find(unit_mid, "unit.power")), "DBM") << "a dB secondary leaves the axis";
  auto const second_off = session.write({{Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(second_off.results.size(), 1u);
  EXPECT_EQ(second_off.results[0].outcome, Outcome::applied) << second_off.results[0].message;

  // Restore what the session found: the selection found — re-selected when it is a catalog id — and the state, the
  // unit.power and the ref_level found at the start.
  auto const restore1 = session.write({{Id{"correction.transducer[1].select"}, Value{std::string{"HE200A-500-3000.pritrd"}}},
                                       {Id{"correction.transducer[1].state"}, Value{false}}});
  ASSERT_EQ(restore1.results.size(), 2u);
  for (auto const &r : restore1.results) {
    EXPECT_EQ(r.outcome, Outcome::applied) << r.id << ": " << r.message;
  }
  auto const restore2 = session.write({{Id{"correction.transducer[2].select"}, Value{std::string{"FSH-Z38.sectrd"}}},
                                       {Id{"correction.transducer[2].state"}, Value{false}}});
  ASSERT_EQ(restore2.results.size(), 2u);
  for (auto const &r : restore2.results) {
    EXPECT_EQ(r.outcome, Outcome::applied) << r.id << ": " << r.message;
  }
  auto const restore3 = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}, {Id{"ref_level"}, Value{-30.0}}});
  ASSERT_EQ(restore3.results.size(), 2u);
  for (auto const &r : restore3.results) {
    EXPECT_EQ(r.outcome, Outcome::applied) << r.id << ": " << r.message;
  }
  // The restored read of the hardware test: the two selections and states plus the axis it restores (the settings query).
  std::vector<Id> restore_watch = transducer_ids;
  restore_watch.push_back(Id{"unit.power"});
  restore_watch.push_back(Id{"ref_level"});
  auto const restored = session.read(restore_watch);
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].select")), "HE200A-500-3000.pritrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[1].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[1].unit")), "DBVM");
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].select")), "FSH-Z38.sectrd");
  EXPECT_FALSE(std::get<bool>(*find(restored, "correction.transducer[2].state")));
  EXPECT_EQ(std::get<std::string>(*find(restored, "correction.transducer[2].unit")), "DB");
  EXPECT_EQ(std::get<std::string>(*find(restored, "unit.power")), "DBM");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "ref_level")), -30.0);
}

// fsh.md §5: an edge entry that would leave the span negative collapses the window onto the written edge, 10 Hz the
// smallest span the FSH accepts; the read-back equals the collapsed window (§2c).
TEST(Fsh, AnFshWindowWithStartAboveStopIsCoerced) {
  Session session{"AFshCoercesAWindowWithStartAboveStop"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_TRUE(find(before, "sweep.start") != nullptr && find(before, "sweep.stop") != nullptr);
  double const start0 = std::get<double>(*find(before, "sweep.start"));
  double const stop0 = std::get<double>(*find(before, "sweep.stop"));

  auto const first = session.log().size();
  auto const above = session.write({{Id{"sweep.start"}, Value{stop0 + 10e6}}});
  ASSERT_EQ(above.results.size(), 1u);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6); // the read-back start of the collapsed window
  auto const sent = session.log().writes_from(first);
  ASSERT_EQ(sent.size(), 3u);
  EXPECT_EQ(sent[0], "FREQ:SPAN 10.000\n"); // the window collapses onto the written edge, span 10 Hz
  EXPECT_TRUE(sent[1].starts_with("FREQ:CENT "));
  EXPECT_EQ(sent[2], settings_query_text);
  auto const collapsed = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const second_mark = session.log().size();
  auto const below = session.write({{Id{"sweep.stop"}, Value{start0}}});
  ASSERT_EQ(below.results.size(), 1u);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const sent2 = session.log().writes_from(second_mark);
  ASSERT_EQ(sent2.size(), 3u);
  EXPECT_EQ(sent2[0], "FREQ:SPAN 10.000\n");
  auto const low = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.stop")), start0);

  // A negative sweep.span rejects every window entry and sends no window command (§2c).
  auto const third_mark = session.log().size();
  auto const negative = session.write({{Id{"sweep.span"}, Value{-5e6}}});
  ASSERT_EQ(negative.results.size(), 1u);
  EXPECT_EQ(negative.results[0].outcome, Outcome::rejected);
  EXPECT_NE(negative.results[0].message.find("the window must end above its start"), std::string::npos);
  EXPECT_EQ(session.log().size(), third_mark) << "the rejected write sent something";

  // The window goes back to what the session found.
  auto const restore = session.write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}});
  ASSERT_EQ(restore.results.size(), 2u);
  for (auto const &result : restore.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.stop")), stop0);
}

// fsh.md §5: the continuous status poll reads the flags, the two display values and the unit in one round trip; the
// poll that reads a front-panel change reports it through changed with the sequence raised by one and calls
// schema_changed for the unit, the next reports nothing (§2d step 1). The hardware session of the same name holds the
// watches the replay runs.
TEST(Fsh, AnFshContinuousStatusPollReportsADisplayChange) {
  FshOptions options;
  options.status_interval = 300ms; // the hardware test's value
  Session session{"AFshContinuousStatusPollSeesADisplayChange", options};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  ASSERT_TRUE(find(before, "ref_level") != nullptr && find(before, "display.range") != nullptr &&
              find(before, "unit.power") != nullptr);

  std::this_thread::sleep_for(400ms); // the poll is due at the first watch
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty()) << "the first poll reads the values the session found";
  EXPECT_EQ(first.schema_changes(), 0u);
  auto const frames = first.frames();
  ASSERT_EQ(frames.size(), 1u);
  auto const sequence = frames[0].settings_sequence;

  // The hardware session changed DISP:TRAC:Y:RLEV to -40, DISP:TRAC:Y to 80 and UNIT:POW to DBUV on a second
  // connection between the watches; the recording's second poll answers the changed values.
  std::this_thread::sleep_for(400ms);
  auto middle = session.fresh_sink();
  middle.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(middle).has_value());
  auto const changed = middle.changed();
  ASSERT_EQ(changed.size(), 1u) << "the poll that reads the change reports it once";
  EXPECT_EQ(changed[0].second, sequence + 1) << "unit.power is shapes_data: the sequence rises first (§6.1)";
  ASSERT_TRUE(find(changed[0].first, "ref_level") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "display.range") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "unit.power") != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "display.range")), 80.0);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(middle.schema_changes(), 1u) << "the unit change is a schema change (device model §4.3)";
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.tag == "spectrum.ref_level") {
      EXPECT_EQ(p.unit, "dBµV");
    }
  }
  auto const middle_frames = middle.frames();
  ASSERT_EQ(middle_frames.size(), 1u);
  EXPECT_EQ(middle_frames[0].settings_sequence, sequence + 1);
  EXPECT_EQ(middle_frames[0].channels[0].unit, "dBµV") << "the frame after the poll carries the new unit";

  std::this_thread::sleep_for(400ms);
  auto third = session.fresh_sink();
  third.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(third).has_value());
  EXPECT_TRUE(third.changed().empty()) << "the next poll, unchanged, reports nothing";
  ASSERT_EQ(third.frames().size(), 1u);
}

// ---- recorded sessions: sweeps ----

TEST(Fsh, AnFshContinuousSweepBecomesAFrame) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const first = session.log().size();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const sent = session.log().writes_from(first);
  ASSERT_GE(sent.size(), 6u);
  EXPECT_EQ(sent[0], "INST?\n");
  EXPECT_EQ(sent[1], "INIT:CONT ON\n");
  EXPECT_EQ(sent[2], "FORM REAL,32\n"); // the watch holds the format: written once per watch, not per frame (§2d)
  // The trace query is asked again while the device's trace is not ready (§2d step 4): the recorded session
  // held empty or short blocks before its first full one.
  EXPECT_TRUE(std::all_of(sent.begin() + 3, sent.end() - 2,
                          [](auto const &w) { return w == "TRAC:DATA? TRACE1\n"; }));
  EXPECT_EQ(sent[sent.size() - 2], "FORM ASC\n"); // the idle of §2d leaves the instrument in ASC
  EXPECT_EQ(sent.back(), "INIT:CONT OFF\n");
  EXPECT_EQ(session.log().count_writes("*ESR?\n", ""), 0);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 0);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1u);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  ASSERT_EQ(frame.channels.size(), 1u);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631u);
  EXPECT_TRUE(std::all_of(levels.begin(), levels.end(), [](float level) { return std::isfinite(level); }));
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_EQ(grid.count, 631u);
  for (Parameter const &p : session.device().schema().parameters) {
    if (p.shapes_data && p.access != Access::write) {
      EXPECT_NE(find(frame.provenance, p.id), nullptr) << "provenance lacks " << p.id;
    }
  }
  EXPECT_LE(frame.time_start, frame.time);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
  EXPECT_FALSE(frame.device_sweep_count.has_value());
}

TEST(Fsh, AnFshCloseDuringAContinuousWatchLeavesTheInstrumentSweepingOff) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::close); // close while the first trace read is in progress
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_TRUE(sink.frames().empty()) << "the pending read is left as it is (§2d)";
  auto device = session.take();
  device.reset(); // the destructor writes FORM ASC and INIT:CONT OFF (§2d)
  auto const entries = session.log().entries();
  ASSERT_GE(entries.size(), 2u);
  EXPECT_TRUE(entries[entries.size() - 2].write);
  EXPECT_EQ(entries[entries.size() - 2].data, "FORM ASC\n");
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "INIT:CONT OFF\n");
}

TEST(Fsh, AnFshSweepInZeroSpanAndWithAnAverage) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm = [&] {
    auto sink = session.fresh_sink();
    ASSERT_TRUE(session.device().run("single_sweep", {}, sink).has_value());
  };
  arm();
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const first_frames = first.frames();
  ASSERT_EQ(first_frames.size(), 1u);
  EXPECT_EQ(first_frames[0].x.unit, "s");
  auto const &grid = std::get<Grid>(first_frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1);
  EXPECT_EQ(grid.count, 631u);
  EXPECT_EQ(std::get<std::vector<float>>(first_frames[0].channels[0].data).size(), 631u);

  session.write({{Id{"sweep.span"}, Value{2e6}},
                 {Id{"sweep_time.auto"}, Value{true}},
                 {Id{"trace[1].mode"}, Value{std::string{"average"}}},
                 {Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  arm();
  auto second = session.fresh_sink();
  second.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(second).has_value());
  auto const second_frames = second.frames();
  ASSERT_EQ(second_frames.size(), 1u);
  EXPECT_EQ(second_frames[0].x.unit, "Hz");
  EXPECT_EQ(std::get<std::string>(*find(second_frames[0].provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(second_frames[0].provenance, "trace[1].average_count")), 4);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 2) << "one INIT per frame, also for the average of 4 sweeps";
}

// The phases of AFshSweepOfTenSecondsReportsProgress; each runs on the state the earlier ones left. As the hardware
// test does, the session is a single-measurement one (`continuous` false) and every measurement is armed with
// `single_sweep` — a call that sends nothing.
struct TenSeconds {
  explicit TenSeconds(Session &session) : session_{session} {}

  void start() {
    session_.write(standard_write());
    session_.write({{Id{"continuous"}, Value{false}}});
    last_ = session_.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{10.0}}}).settings_sequence;
  }
  void arm() {
    auto sink = session_.fresh_sink();
    EXPECT_TRUE(session_.device().run("single_sweep", {}, sink).has_value());
  }
  // Phase 1: one frame.
  std::unique_ptr<TestSink> phase1() {
    arm();
    auto sink = std::make_unique<TestSink>(session_.log_ptr());
    sink->idle_after_frames(1);
    EXPECT_TRUE(session_.device().acquire(*sink).has_value());
    return sink;
  }
  // The pause of a phase: acquire returns after the k-th poll of the measurement and leaves it pending; k is the last poll the
  // recording kept before the hardware test's next call (26 in phase 2, 24 in phase 3), or any earlier one (phase 4).
  void pause(int k) {
    arm();
    auto sink = session_.fresh_sink();
    sink.stop_after("*ESR?\n", k, StopReason::pause, "*CLS;:INIT;*OPC\n");
    auto const done = session_.device().acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done ? "" : done.error().message);
    EXPECT_TRUE(sink.frames().empty());
  }
  std::vector<Frame> frame() {
    auto sink = session_.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session_.device().acquire(sink).has_value());
    return sink.frames();
  }
  // Phase 2: a read during the sweep, then its frame.
  void phase2() {
    pause(26);
    auto const values = session_.read();
    EXPECT_EQ(values.size(), 32u); // the readable set grew with display.range (P5f), unit.power (P5p1) and the six transducer ids (P5p2)
    EXPECT_EQ(frame().size(), 1u);
  }
  // Phase 3: a write of rbw during the sweep; returns what the write said and the next frames.
  std::pair<WriteReport, std::vector<Frame>> phase3() {
    pause(24);
    auto const before = session_.log().size();
    auto report = session_.write({{Id{"rbw"}, Value{10e3}}});
    aborts_ = session_.log().writes_from(before);
    arm(); // the write aborted the measurement; the hardware test re-arms before the next acquire
    return {report, frame()};
  }
  Session &session_;
  std::uint64_t last_ = 0;
  std::vector<std::string> aborts_;
};

TEST(Fsh, AnFshLongSweepReportsProgressAndNoBusy) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  auto const sink = run.phase1();
  ASSERT_EQ(sink->frames().size(), 1u);
  auto const reports = sink->reports();
  ASSERT_GE(reports.size(), 2u);
  EXPECT_TRUE(std::ranges::is_sorted(reports));
  EXPECT_TRUE(std::ranges::all_of(reports, [](double f) { return f >= 0 && f <= 0.99; }));
  EXPECT_EQ(sink->busy_count(), 0u);
}

TEST(Fsh, AnFshWriteDuringASweepAbortsItAndDropsTheFrame) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  auto const [report, frames] = run.phase3();
  std::vector<std::string> const expected_head{"ABOR\n", "*CLS\n", "BAND 10000\n"};
  ASSERT_GE(run.aborts_.size(), 3u);
  EXPECT_TRUE(std::equal(expected_head.begin(), expected_head.end(), run.aborts_.begin())) << "ABOR and *CLS come before BAND 10000";
  EXPECT_EQ(report.settings_sequence, run.last_ + 1);
  ASSERT_EQ(frames.size(), 1u) << "no frame of the aborted measurement";
  EXPECT_EQ(frames[0].settings_sequence, report.settings_sequence);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0].provenance, "rbw")), 10e3);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshWriteOfContinuousAndReadDuringASweepKeepIt) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  // phase 2: the read during the sweep neither aborts it nor starts another
  run.pause(26);
  auto const inits_before = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const first = session.log().size();
  auto const values = session.read();
  EXPECT_FALSE(values.empty());
  for (auto const &w : session.log().writes_from(first)) {
    EXPECT_NE(w, "ABOR\n");
  }
  EXPECT_EQ(run.frame().size(), 1u);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits_before) << "the paused measurement is finished without a second INIT";
  run.phase3();
  // phase 4: continuous off alone keeps the paused sweep
  run.pause(5);
  auto const aborts = session.log().count_writes("ABOR\n", "");
  auto const inits = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const report = session.write({{Id{"continuous"}, Value{false}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), aborts);
  EXPECT_EQ(run.frame().size(), 1u);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits) << "no second INIT for the paused measurement";
}

TEST(Fsh, AnFshWithContinuousOffMeasuresOnlyWhenArmed) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  run.phase3();
  run.pause(5);
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_EQ(run.frame().size(), 1u);
  auto const first = session.log().size();
  auto idle = session.fresh_sink();
  EXPECT_TRUE(session.device().acquire(idle).has_value());
  EXPECT_TRUE(idle.frames().empty());
  EXPECT_EQ(session.log().writes_from(first), std::vector<std::string>{"INST?\n"}) << "a stopped analyzer only checks its mode";
  auto const armed = session.device().run("single_sweep", {}, session.sink());
  ASSERT_TRUE(armed.has_value());
  EXPECT_EQ(run.frame().size(), 1u);
  auto const unknown = session.device().run("nothing", {}, session.sink());
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST(Fsh, AnFshPauseDuringASweepLeavesItPending) {
  Session session{"AFshSweepsOnce.quiet"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto paused = session.fresh_sink();
  paused.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(paused);
  // The call ran the step-3 wait (~120 ms at the recorded sweep time) before the query write, and the pause
  // ended it at the first stop check after that write: the block read has not started.
  EXPECT_GE(seconds_since(begin), 0.1);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_TRUE(paused.frames().empty());
  auto const before = session.log().entries();
  ASSERT_FALSE(before.empty());
  EXPECT_TRUE(before.back().write);
  EXPECT_EQ(before.back().data, "TRAC:DATA? TRACE1\n");
  auto const mark = session.log().size();
  auto resumed = session.fresh_sink();
  resumed.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(resumed).has_value());
  auto const entries = session.log().entries();
  ASSERT_GT(entries.size(), mark);
  EXPECT_FALSE(entries[mark].write) << "the pending query is read, not re-written before its reply";
  EXPECT_EQ(resumed.frames().size(), 1u);
  EXPECT_EQ(session.log().count_writes("INIT:CONT ON\n", ""), 1);
  EXPECT_LE(longest_gap_ms(resumed.stop_times()), 60.0) << "stop checks are at most 50 ms apart";
}

TEST(Fsh, AnFshCloseDuringASweepReturnsAtOnceAndTheDestructorOnlyAborts) {
  Session session{"AFshCloseDuringASweepReturnsWithin200Ms"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{30.0}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 1, StopReason::close);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  EXPECT_LT(seconds_since(begin), 0.05);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  auto device = session.take();
  device.reset(); // the destructor writes ABOR and reads nothing
  auto const entries = session.log().entries();
  ASSERT_FALSE(entries.empty());
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "ABOR\n");
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshPollsStatusAtItsInterval) {
  FshOptions options;
  options.status_interval = 1000ms;
  Session session{"AFshOpens.status", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto const first_mark = session.log().size();
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_EQ(session.log().writes_from(first_mark),
            (std::vector<std::string>{"INST?\n", settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n"}));
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1u);
  EXPECT_EQ(changed[0].second, 2u) << "a shaping change raises the sequence before it is reported";
  ASSERT_NE(find(changed[0].first, "ref_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), -20.0);
  ASSERT_NE(find(changed[0].first, "unit.power"), nullptr);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(first.schema_changes(), 1u) << "the unit change is a schema change (device model §4.3)";
  auto const second_mark = session.log().size();
  auto second = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(second).has_value());
  EXPECT_EQ(session.log().writes_from(second_mark), std::vector<std::string>{"INST?\n"});
  EXPECT_TRUE(second.changed().empty());
}

TEST(Fsh, AnUnchangedStatusReportsNothing) {
  FshOptions options;
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty());
}

TEST(Fsh, AnFshSweepOlderThanItsLimitReturnsATimeoutWithoutAbort) {
  FshOptions options = Session::default_options();
  options.sweep_limit_floor = 0ms;
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.late", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  double const two_t = 2 * (0.1 + 0.3);
  EXPECT_GE(took, two_t);
  EXPECT_LE(took, two_t + 0.11);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 0) << "a late sweep is not aborted";
}

TEST(Fsh, AnFshReplyLostAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  EXPECT_GE(took, 5.0);
  EXPECT_LE(took, 5.2);
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  (void)session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "*ESR? bit 0 is cleared: nothing is left to poll";
}

// The same reply limit met through a read: the flags query was written and a write paused the acquire before its
// reply was read; the device then stops answering. settle() abandons the reply the way step_measurement does: the
// measurement ended with it, so the next acquire starts a new one and never polls *ESR? for the old one.
TEST(Fsh, AnFshSettleTimeoutAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto paused = session.fresh_sink();
  paused.stop_after("STAT:QUES?;:STAT:QUES:POW?\n", 1, StopReason::pause, "*CLS;:INIT;*OPC\n");
  ASSERT_TRUE(session.device().acquire(paused).has_value());
  EXPECT_TRUE(paused.frames().empty());
  auto const begin = std::chrono::steady_clock::now();
  auto const settled = session.device().read({}, session.sink());
  double const took = seconds_since(begin);
  ASSERT_FALSE(settled.has_value());
  EXPECT_EQ(settled.error().code, Code::timeout) << settled.error().message;
  EXPECT_GE(took, 5.0);
  EXPECT_LE(took, 5.2);
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  (void)session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "the measurement ended with the flags reply; the next acquire starts a new one";
}

TEST(Fsh, NoFshRecordingContainsAnUnlistedCommand) {
  std::vector<std::string> const exact{"*IDN?", "*OPT?", "*CLS", "INST?", "INST SAN", "SOUR:TG:POW -40", "INIT:CONT OFF", "INIT:CONT ON",
                                       "FORM ASC", "FORM REAL,32", "FREQ:MODE SWE", "TRIG:SOUR IMM",
                                       "*CLS;:INIT;*OPC", "*ESR?", "STAT:QUES?;:STAT:QUES:POW?", "TRAC:DATA? TRACE1", "ABOR",
                                       "SYST:POW:SOUR?", "SYST:POW:STAT?", "SYST:ERR?",
                                       "MMEM:CDIR?", "MMEM:CAT?", "CORR:TRAN1:SEL?", "CORR:TRAN2:SEL?",
                                       "CORR:TRAN1:STAT?", "CORR:TRAN2:STAT?",
                                       "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?", "CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
                                       "CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;:CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?",
                                       "STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?",
                                       std::string{settings_query_text, std::string_view{settings_query_text}.size() - 1}};
  std::vector<std::string> const with_argument{"FREQ:SPAN ", "FREQ:CENT ", "BAND ", "BAND:VID ", "BAND:AUTO ", "BAND:VID:AUTO ",
                                               "INP:ATT:AUTO ", "SWE:TIME:AUTO ", "INP:GAIN:STAT ", "DISP:TRAC:MODE ", "DET ",
                                               "DISP:TRAC:Y ", "DISP:TRAC:Y:RLEV ", "DISP:TRAC:Y:RLEV:OFFS ", "INP:ATT ", "SWE:TIME ",
                                               "SWE:COUN ", "UNIT:POW ", "MMEM:CDIR ", "CORR:TRAN1:SEL ", "CORR:TRAN2:SEL ",
                                               "CORR:TRAN1 ", "CORR:TRAN2 "};
  std::size_t files = 0;
  for (auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_FSH_DATA}) {
    if (entry.path().extension() != ".jsonl") {
      continue;
    }
    ++files;
    std::ifstream in{entry.path()};
    for (std::string line; std::getline(in, line);) {
      auto const mark = line.find("\"dir\":\"tx\"");
      if (mark == std::string::npos) {
        continue;
      }
      auto const begin = line.find("\"data\":\"", mark) + 8;
      std::string command = line.substr(begin, line.rfind('"') - begin);
      ASSERT_TRUE(command.ends_with("\\n")) << entry.path() << ": " << line;
      command.resize(command.size() - 2);
      bool const known = std::ranges::find(exact, command) != exact.end() ||
                         std::ranges::any_of(with_argument, [&](auto const &prefix) { return command.starts_with(prefix) && command.size() > prefix.size(); });
      EXPECT_TRUE(known) << entry.path().filename() << " sends '" << command << "'";
      for (auto const *never : {"*RST", "SYST:PRES", "SYST:COMM", "SOUR:"}) {
        if (command.starts_with(never)) {
          EXPECT_EQ(command, "SOUR:TG:POW -40") << "a forbidden command: " << command;
        }
      }
      if (command.starts_with("INST ")) {
        EXPECT_EQ(command, "INST SAN");
      }
    }
  }
  EXPECT_GE(files, 8u);
}

} // namespace
