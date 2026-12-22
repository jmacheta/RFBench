// The benchmark's device: it replays one prepared block, so the data path is measured and not a signal generator.
// Addresses: bench:iq?samples=N&rate=R (N complex samples a block) and bench:trace?points=N&rate=R (two real channels);
// rate is in values per second and channel, 0 or absent: as fast as the consumer takes them.

#include <chrono>
#include <complex>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/plugin.hpp"

namespace {

using namespace rfbench::device;

class Replay final : public Device {
public:
  Replay(bool iq, std::uint32_t count, double rate) : iq(iq), count(count), rate(rate) {
    if (iq) {
      block.push_back(Channel{.id = "rx[1]", .unit = "", .data = std::vector<std::complex<float>>(count, {0.5F, -0.5F})});
    } else {
      block.push_back(Channel{.id = "trace[1]", .unit = "dBm", .data = std::vector<float>(count, -90.0F)});
      block.push_back(Channel{.id = "trace[2]", .unit = "dBm", .data = std::vector<float>(count, -95.0F)});
    }
  }

  Schema schema() override {
    Schema schema;
    schema.device_label = "Benchmark replay";
    Stream stream;
    stream.id = iq ? "rx" : "spectrum";
    stream.label = stream.id;
    stream.kind = iq ? StreamKind::iq : StreamKind::trace;
    for (auto const &channel : block) {
      stream.channels.push_back(channel.id);
    }
    schema.streams.push_back(std::move(stream));
    return schema;
  }

  Result<Values> read(std::span<const Id>, Progress &) override { return Values{}; }

  Result<WriteReport> write(Values const &, Progress &) override { return WriteReport{}; }

  Result<Values> run(Id const &, Values const &, Progress &) override { return Values{}; }

  Result<void> acquire(Sink &sink) override {
    auto next = std::chrono::steady_clock::now();
    while (sink.stop_requested() == StopReason::none) {
      Frame frame;
      frame.stream = iq ? "rx" : "spectrum";
      frame.time_start = frame.time = std::chrono::system_clock::now();
      frame.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = count}, .unit = iq ? "s" : "Hz"};
      frame.channels = block; // the copy a plugin makes out of its read buffer
      sink.frame(std::move(frame));
      if (rate > 0) {
        next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(count / rate));
        std::this_thread::sleep_until(next);
      }
    }
    return {};
  }

private:
  bool iq;
  std::uint32_t count;
  double rate;
  std::vector<Channel> block;
};

class ReplayDriver final : public Driver {
public:
  std::string_view name() const override { return "bench"; }

  std::vector<Found> discover(DiscoveryContext const &) override { return {}; }

  Result<std::unique_ptr<Device>> open(std::string_view address, Host &, Progress &) override {
    auto const parsed = parse_address(address);
    if (!parsed.has_value()) {
      return std::unexpected(parsed.error());
    }
    bool const iq = parsed->locator == "iq";
    auto const option = [&](char const *key, double fallback) {
      auto const found = parsed->options.find(key);
      return found == parsed->options.end() ? fallback : std::stod(found->second);
    };
    auto const count = static_cast<std::uint32_t>(option(iq ? "samples" : "points", iq ? 16384 : 100000));
    return std::make_unique<Replay>(iq, count, option("rate", 0));
  }
};

} // namespace

RFBENCH_PLUGIN(ReplayDriver)
