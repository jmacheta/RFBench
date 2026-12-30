#include <algorithm>
#include <atomic>
#include <chrono>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "civetweb.h"
#include "rfbench/device/json.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/host/hosted.hpp"
#include "rfbench/measure/iq_view.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/spectrum.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/http_server.hpp"

namespace {
std::atomic<std::uint64_t> allocations{0};
std::atomic<std::uint64_t> allocated_bytes{0};
} // namespace

// NOLINTBEGIN: the counting allocator
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // false positive on a replaced operator new
void *operator new(std::size_t size) {
  allocations.fetch_add(1, std::memory_order_relaxed);
  allocated_bytes.fetch_add(size, std::memory_order_relaxed);
  void *const memory = std::malloc(size == 0 ? 1 : size);
  if(memory == nullptr) {
    throw std::bad_alloc{};
  }
  return memory;
}
void operator delete(void *memory) noexcept { std::free(memory); }
void operator delete(void *memory, std::size_t) noexcept { std::free(memory); }
// NOLINTEND

namespace {

using namespace rfbench;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Options {
  double seconds = 3;
  std::string mode = "latest";
  int block = 16384;
  int points = 100000;
  double rate = 0;
  std::string device;
  std::string stream;
  std::vector<std::pair<std::string, std::string>> writes;
  std::vector<std::filesystem::path> plugins;
  bool hosted = false;
};

struct Case {
  std::string name;
  std::string address;
  std::string stream;
  std::vector<std::pair<std::string, Json>> writes;
  std::filesystem::path plugins;
};

double cpu_seconds(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return static_cast<double>(now.tv_sec) + (static_cast<double>(now.tv_nsec) * 1e-9);
}

std::size_t values_of(device::Frame const &frame) {
  std::size_t count = 0;
  for(auto const &channel : frame.channels) {
    std::visit([&](auto const &data) { count += data.size(); }, channel.data);
  }
  return count;
}

std::size_t bytes_of(device::Frame const &frame) {
  std::size_t bytes = 0;
  for(auto const &channel : frame.channels) {
    std::visit([&](auto const &data) { bytes += data.size() * sizeof(data[0]); }, channel.data);
  }
  return bytes;
}

void line(char const *stage, double seconds, double frames, double bytes, double values, double cpu, double allocs, double alloc_bytes,
          double dropped) {
  double const per = std::max(frames, 1.0);
  std::printf("  %-10s %9.1f MB/s %8.2f MS/s %9.1f frames/s %9.1f us CPU/frame %7.1f allocs/frame %9.1f KB/frame  dropped %.0f\n", stage,
              bytes / seconds / 1e6, values / seconds / 1e6, frames / seconds, cpu / per * 1e6, allocs / per, alloc_bytes / per / 1e3, dropped);
  std::fflush(stdout);
}

class NullHost final : public device::Host {
public:
  void log(device::Level, std::string) override {}
  std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

class NullProgress final : public device::Progress {
public:
  void report(double, std::string_view) override {}
  void busy_until(Clock::time_point, std::string_view) override {}
  void not_busy() override {}
  device::StopReason stop_requested() const override { return device::StopReason::none; }
};

class Consumer final : public device::RunnerEvents {
public:
  void schema(device::Schema, device::Values, std::uint64_t) override {}
  void values(device::Values, std::uint64_t) override {}
  void busy(std::optional<Clock::time_point>, std::string) override {}
  void unresponsive(std::optional<Clock::time_point>) override {}
  void progress(device::OperationId, double, std::string) override {}
  void closed(std::optional<device::Error> reason) override {
    if(reason.has_value()) {
      std::fprintf(stderr, "device closed: %s\n", reason->message.c_str());
    }
  }
  void frame(std::shared_ptr<device::Frame const> frame) override {
    std::scoped_lock const lock{mutex};
    thread_cpu = cpu_seconds(CLOCK_THREAD_CPUTIME_ID);
    if(counting) {
      ++frames;
      bytes += bytes_of(*frame);
      samples += values_of(*frame);
      gaps += frame->gap ? 1U : 0U;
    }
    last = std::move(frame);
  }

  std::mutex mutex;
  bool counting = false;
  std::uint64_t frames = 0, bytes = 0, samples = 0, gaps = 0;
  double thread_cpu = 0;
  std::shared_ptr<device::Frame const> last;
};

std::shared_ptr<device::Frame const> runner_stage(Case const &one, Options const &options) {
  auto const driver_name = one.address.substr(0, one.address.find(':'));
  auto const module = one.plugins / ("rfbench_plugin_" + driver_name + ".so");
  auto library = options.hosted ? device::PluginLibrary::adopt(std::make_unique<host::HostedDriver>(driver_name, module, RFBENCH_BENCH_HOST))
                                : device::PluginLibrary::load(module);
  if(!library.has_value()) {
    std::fprintf(stderr, "%s\n", library.error().message.c_str());
    return nullptr;
  }
  auto host = std::make_unique<NullHost>();
  NullProgress progress;
  auto opened = (*library)->driver().open(one.address, *host, progress);
  if(!opened.has_value()) {
    std::fprintf(stderr, "%s\n", opened.error().message.c_str());
    return nullptr;
  }
  device::SteadyClock const clock;
  Consumer consumer;
  device::DeviceRunner runner(*library, std::move(*opened), std::move(host), consumer, clock);
  for(auto const &[id, value] : one.writes) {
    device::Value converted = value.is_string() ? device::Value{value.get<std::string>()} : device::Value{value.get<double>()};
    runner.write({{id, std::move(converted)}}, [](auto) {});
  }
  runner.watch();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  double cpu = 0;
  std::uint64_t allocs = 0, alloc_bytes = 0;
  {
    std::scoped_lock const lock{consumer.mutex};
    consumer.counting = true;
    cpu = consumer.thread_cpu;
    allocs = allocations;
    alloc_bytes = allocated_bytes;
  }
  auto const begin = Clock::now();
  std::this_thread::sleep_for(std::chrono::duration<double>(options.seconds));
  double const seconds = std::chrono::duration<double>(Clock::now() - begin).count();
  std::shared_ptr<device::Frame const> last;
  {
    std::scoped_lock const lock{consumer.mutex};
    consumer.counting = false;
    line("runner", seconds, static_cast<double>(consumer.frames), static_cast<double>(consumer.bytes), static_cast<double>(consumer.samples),
         consumer.thread_cpu - cpu, static_cast<double>(allocations - allocs), static_cast<double>(allocated_bytes - alloc_bytes),
         static_cast<double>(consumer.gaps));
    last = consumer.last;
  }
  runner.unwatch();
  runner.close();
  return last;
}

void local_stages(device::Frame const &frame, Options const &options) {
  auto const stage = [&](char const *name, auto &&body) {
    std::uint64_t frames = 0;
    auto const allocs = allocations.load();
    auto const alloc_bytes = allocated_bytes.load();
    double const cpu = cpu_seconds(CLOCK_THREAD_CPUTIME_ID);
    auto const begin = Clock::now();
    auto const end = begin + std::chrono::duration<double>(options.seconds);
    while(Clock::now() < end) {
      body();
      ++frames;
    }
    double const seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    auto const count = static_cast<double>(frames);
    line(name, seconds, count, count * static_cast<double>(bytes_of(frame)), count * static_cast<double>(values_of(frame)),
         cpu_seconds(CLOCK_THREAD_CPUTIME_ID) - cpu, static_cast<double>(allocations - allocs), static_cast<double>(allocated_bytes - alloc_bytes),
         0);
  };
  server::EncodedFrame encoded;
  stage("encode", [&] { encoded = std::make_shared<std::string const>(device::encode_frame(frame, "d")); });
  stage("decode", [&] { std::ignore = device::decode_frame(*encoded); });
  if(frame.stream == "spectrum") {
    auto const traces = [&](char const *name, std::vector<measure::TraceMode> const &modes, bool running) {
      measure::Settings settings{};
      for(std::size_t index = 0; index < modes.size(); ++index) {
        settings.traces[index].mode = modes[index];
      }
      measure::Processor processor{std::move(settings)};
      device::Schema const schema{};
      auto fed = std::make_shared<device::Frame>(frame);
      std::ignore = processor.process(fed, schema, 0);
      if(running) {
        fed->complete = false;
        fed->swept = static_cast<std::uint32_t>(values_of(frame) / 2);
      }
      stage(name, [&] {
        ++fed->sequence;
        std::ignore = processor.process(fed, schema, 0);
      });
    };
    using enum measure::TraceMode;
    traces("write", {clear_write}, false);
    traces("average", {average}, false);
    traces("3 traces", {clear_write, average, max_hold}, false);
    traces("running", {clear_write, average, max_hold}, true);
  }
  server::SendQueue queue;
  queue.set_streams("d", {{frame.stream, options.mode == "all" ? server::Delivery::all : server::Delivery::latest}});
  stage("queue", [&] {
    queue.push_frame("d", frame.stream, encoded, false);
    std::ignore = queue.pop(std::chrono::milliseconds(0));
  });
}

struct Client {
  mg_connection *conn = nullptr;
  std::chrono::milliseconds delay{0};
  std::mutex mutex;
  std::vector<Json> answers;
  std::uint64_t frames = 0, bytes = 0, first = 0, last = 0;

  static int on_data(mg_connection *, int bits, char *data, std::size_t length, void *user) {
    auto &self = *static_cast<Client *>(user);
    if((bits & 0xF) == MG_WEBSOCKET_OPCODE_TEXT) {
      std::scoped_lock const lock{self.mutex};
      self.answers.push_back(Json::parse(data, data + length, nullptr, false));
    } else if((bits & 0xF) == MG_WEBSOCKET_OPCODE_BINARY && length > 4) {
      std::string_view const message{data, std::min<std::size_t>(length, 600)};
      auto const at = message.find("\"sequence\":");
      auto const sequence = at == std::string_view::npos ? 0 : std::strtoull(data + at + 11, nullptr, 10);
      {
        std::scoped_lock const lock{self.mutex};
        ++self.frames;
        self.bytes += length;
        self.first = self.first == 0 ? sequence : self.first;
        self.last = sequence;
      }
      std::this_thread::sleep_for(self.delay);
    }
    return 1;
  }

  ~Client() {
    if(conn != nullptr) {
      mg_close_connection(conn);
    }
  }

  bool connect(std::uint16_t port) {
    char error[256] = {0};
    conn = mg_connect_websocket_client("127.0.0.1", port, 0, error, sizeof(error), "/ws", nullptr, &Client::on_data, nullptr, this);
    return conn != nullptr;
  }

  Json call(std::string const &method, Json params) {
    static int id = 0;
    int const sent = ++id;
    auto const text = Json{{"id", sent}, {"method", method}, {"params", std::move(params)}}.dump();
    mg_websocket_client_write(conn, MG_WEBSOCKET_OPCODE_TEXT, text.data(), text.size());
    auto const end = Clock::now() + std::chrono::seconds(10);
    while(Clock::now() < end) {
      {
        std::scoped_lock const lock{mutex};
        for(auto const &answer : answers) {
          if(answer.contains("id") && answer["id"] == sent) {
            if(answer.contains("error")) {
              std::fprintf(stderr, "%s: %s\n", method.c_str(), answer["error"].dump().c_str());
              return {};
            }
            return answer.value("result", Json::object());
          }
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::fprintf(stderr, "%s: no answer\n", method.c_str());
    return {};
  }
};

// The last one sleeps `slow` in every frame. CPU and allocations are the whole process's, the clients included.
void server_stage(Case const &one, Options const &options, int clients, std::chrono::milliseconds slow) {
  server::PluginHosting const hosting{.program = options.hosted ? RFBENCH_BENCH_HOST : "",
                                      .overrides = {{one.address.substr(0, one.address.find(':')), true}}};
  server::DeviceManager manager({one.plugins}, {}, {}, hosting);
  auto http = server::HttpServer::start(manager, "127.0.0.1", 0, std::filesystem::temp_directory_path());
  if(!http.has_value()) {
    std::fprintf(stderr, "%s\n", http.error().message.c_str());
    return;
  }
  std::vector<std::unique_ptr<Client>> all;
  std::string device;
  for(int i = 0; i < clients; ++i) {
    auto &client = *all.emplace_back(std::make_unique<Client>());
    if(!client.connect(http->port())) {
      return;
    }
    client.call("hello", {{"protocol", 2}});
    if(i == 0) {
      device = client.call("device.open", {{"address", one.address}}).value("device", "");
      if(!one.writes.empty()) {
        Json changes = Json::array();
        for(auto const &[id, value] : one.writes) {
          changes.push_back({id, value});
        }
        client.call("device.write", {{"device", device}, {"changes", std::move(changes)}});
      }
    }
  }
  if(slow.count() > 0) {
    all.back()->delay = slow;
  }
  for(auto &client : all) {
    client->call("device.watch", {{"device", device}, {"streams", {{one.stream, options.mode}}}});
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  std::vector<std::uint64_t> first, frames, bytes;
  for(auto &client : all) {
    std::scoped_lock const lock{client->mutex};
    first.push_back(client->last);
    frames.push_back(client->frames);
    bytes.push_back(client->bytes);
  }
  double const cpu = cpu_seconds(CLOCK_PROCESS_CPUTIME_ID);
  auto const allocs = allocations.load();
  auto const alloc_bytes = allocated_bytes.load();
  auto const begin = Clock::now();
  std::this_thread::sleep_for(std::chrono::duration<double>(options.seconds));
  double const seconds = std::chrono::duration<double>(Clock::now() - begin).count();
  double const spent = cpu_seconds(CLOCK_PROCESS_CPUTIME_ID) - cpu;
  auto const allocs_spent = static_cast<double>(allocations - allocs);
  auto const alloc_bytes_spent = static_cast<double>(allocated_bytes - alloc_bytes);
  for(std::size_t i = 0; i < all.size(); ++i) {
    auto &client = *all[i];
    std::scoped_lock const lock{client.mutex};
    auto const got = static_cast<double>(client.frames - frames[i]);
    auto const produced = static_cast<double>(client.last - first[i]); // by sequence: what the device delivered
    double const payload = got > 0 ? static_cast<double>(client.bytes - bytes[i]) : 0;
    std::string const name = "ws " + std::to_string(clients) + (slow.count() > 0 ? " slow" : "") + " #" + std::to_string(i + 1);
    line(name.c_str(), seconds, got, payload, got > 0 ? payload / 4 / (one.stream == "rx" ? 2 : 1) : 0, spent, allocs_spent, alloc_bytes_spent,
         std::max(produced - got, 0.0));
    if(i == 0) { // the first client reads fast, so its sequence numbers follow the device
      std::printf("             device produced %.1f frames/s\n", produced / seconds);
    }
  }
}

void run(Case const &one, Options const &options) {
  std::printf("case %s (%s)\n", one.name.c_str(), one.address.c_str());
  auto const frame = runner_stage(one, options);
  if(frame == nullptr) {
    std::fprintf(stderr, "no frame\n");
    return;
  }
  std::printf("  frame: %zu values, %zu data bytes\n", values_of(*frame), bytes_of(*frame));
  local_stages(*frame, options);
  server_stage(one, options, 1, {});
  server_stage(one, options, 2, {});
  server_stage(one, options, 2, std::chrono::milliseconds(200));
}

// On one core, as the server runs it, without its queue.
template <class Computation> void iq_stage(char const *name, Computation computation, std::size_t block, double rate, Options const &options) {
  device::Schema schema;
  for(auto const *id : {"iq.center", "iq.sample_rate"}) {
    device::Parameter parameter{};
    parameter.id = id;
    parameter.tag = id;
    schema.parameters.push_back(parameter);
  }
  device::Frame frame{};
  frame.stream = "rx";
  frame.provenance = {{"iq.center", 1e9}, {"iq.sample_rate", rate}};
  std::vector<std::complex<float>> samples(block);
  for(std::size_t n = 0; n < block; ++n) {
    samples[n] = std::complex<float>(std::polar(0.5, 0.1 * static_cast<double>(n)));
  }
  frame.channels.push_back(device::Channel{.id = "rx[1]", .unit = "", .data = std::move(samples)});
  std::uint64_t blocks = 0;
  std::uint64_t updates = 0;
  double const cpu = cpu_seconds(CLOCK_THREAD_CPUTIME_ID);
  auto const begin = Clock::now();
  auto const end = begin + std::chrono::duration<double>(options.seconds);
  auto const allocs = allocations.load();
  auto const alloc_bytes = allocated_bytes.load();
  while(Clock::now() < end) {
    frame.sequence = ++blocks;
    updates += computation.add(frame, schema).size();
  }
  double const seconds = std::chrono::duration<double>(Clock::now() - begin).count();
  auto const count = static_cast<double>(blocks);
  double const signal_s = count * static_cast<double>(block) / rate;
  std::printf("case %s (%.2f MS/s, blocks of %zu samples, %.0f frames per second of stream time, %.1f times real time)\n", name, rate / 1e6, block,
              static_cast<double>(updates) / signal_s, signal_s / seconds);
  line("compute", seconds, count, count * static_cast<double>(bytes_of(frame)), count * static_cast<double>(block),
       cpu_seconds(CLOCK_THREAD_CPUTIME_ID) - cpu, static_cast<double>(allocations - allocs), static_cast<double>(allocated_bytes - alloc_bytes), 0);
}

} // namespace

int main(int argc, char **argv) {
  Options options;
  for(int i = 1; i + 1 < argc; i += 2) {
    std::string const key = argv[i];
    std::string const value = argv[i + 1];
    if(key == "--seconds") {
      options.seconds = std::stod(value);
    } else if(key == "--mode") {
      options.mode = value;
    } else if(key == "--block") {
      options.block = std::stoi(value);
    } else if(key == "--points") {
      options.points = std::stoi(value);
    } else if(key == "--rate") {
      options.rate = std::stod(value);
    } else if(key == "--device") {
      options.device = value;
    } else if(key == "--stream") {
      options.stream = value;
    } else if(key == "--host") {
      options.hosted = value == "on";
    } else if(key == "--plugins") {
      options.plugins.emplace_back(value);
    } else if(key == "--write") {
      auto const eq = value.find('=');
      options.writes.emplace_back(value.substr(0, eq), value.substr(eq + 1));
    } else {
      std::fprintf(stderr, "unknown option %s\n", key.c_str());
      return 2;
    }
  }
  auto const own = std::filesystem::path{RFBENCH_BENCH_PLUGINS};
  // The server's plugin directory lies next to the bench's build directory: <build>/<config>/plugins.
  auto const server_plugins = own.parent_path().parent_path() / own.filename() / "plugins";
  if(!options.device.empty()) {
    Case one{.name = "device",
             .address = options.device,
             .stream = options.stream,
             .writes = {},
             .plugins = options.plugins.empty() ? server_plugins : options.plugins.front()};
    for(auto const &[id, value] : options.writes) {
      char *end = nullptr;
      double const number = std::strtod(value.c_str(), &end);
      one.writes.emplace_back(id, end != value.c_str() && *end == '\0' ? Json(number) : Json(value));
    }
    run(one, options);
    return 0;
  }
  std::string const rate = "&rate=" + std::to_string(options.rate);
  run({.name = "iq replay", .address = "bench:iq?samples=" + std::to_string(options.block) + rate, .stream = "rx", .writes = {}, .plugins = own},
      options);
  run({.name = "large trace replay",
       .address = "bench:trace?points=" + std::to_string(options.points) + rate,
       .stream = "spectrum",
       .writes = {},
       .plugins = own},
      options);
  run({.name = "sim iq at 4 MS/s",
       .address = "sim:analyzer",
       .stream = "rx",
       .writes = {{"mode", Json("iq")}, {"iq.sample_rate", Json(4e6)}},
       .plugins = server_plugins},
      options);
  auto const block = static_cast<std::size_t>(options.block);
  constexpr double iq_rate = 61.44e6;
  iq_stage("spectrum from IQ, 4096 points", measure::IqSpectrum{measure::SpectrumSpec{}}, block, iq_rate, options);
  // Captures of 0.1 s without a pause: every sample counts.
  iq_stage("IQ views at the full rate, mixed to an offset", measure::IqView{{.span = 0.1, .offset = 1e6}}, block, iq_rate, options);
  iq_stage("IQ views with FM demodulation, 200 kHz filter",
           measure::IqView{{.span = 0.1, .offset = 1e6, .bandwidth = 200e3, .demod = measure::Demod::fm, .low_pass = 15e3}}, block, iq_rate, options);
  iq_stage("IQ views, 1 MHz channel filter", measure::IqView{{.span = 0.1, .offset = 1e6, .bandwidth = 1e6}}, block, iq_rate, options);
  iq_stage("IQ views, 20 MHz channel filter", measure::IqView{{.span = 0.1, .offset = 1e6, .bandwidth = 20e6}}, block, iq_rate, options);
  iq_stage("IQ views, the widest channel filter", measure::IqView{{.span = 0.1, .offset = 1e6, .bandwidth = 0.8 * iq_rate}}, block, iq_rate, options);
  return 0;
}
