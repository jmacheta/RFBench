#ifndef RFBENCH_PLUGIN_SOAPY_RECEIVE_STREAM_HPP
#define RFBENCH_PLUGIN_SOAPY_RECEIVE_STREAM_HPP

#include <array>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

#include "rfbench/plugins/soapy/soapy_api.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

struct DriverProfile;

// One whole block of every stream channel; the samples are in ReceiveStream::samples until the next read.
struct Block {
  double time_s = 0;    // since the run's start
  bool gap = false;     // samples are missing before or inside it
  bool clipped = false; // a sample at full scale
};

// The RX stream: its handle, buffers and clock. Every block it hands out is free of samples from before the last retune.
class ReceiveStream {
public:
  struct Setup {
    std::vector<std::size_t> channels;
    std::map<std::string, std::string> args;
    std::size_t buffer = 0;     // the buffer length asked for, 0 the driver's own
    bool module_queues = false; // the module's buffers still hold old samples after a queue drain
  };
  // A block with lost samples inside: handed out with `gap`, or read again.
  enum class Holes : std::uint8_t { mark, drop };

  // `rate` is the device's sample rate, read at every use.
  ReceiveStream(Soapy &sdr, device::Clock const &clock, double const &rate, DriverProfile const &profile, std::string format);
  ~ReceiveStream();
  ReceiveStream(ReceiveStream const &) = delete;
  ReceiveStream &operator=(ReceiveStream const &) = delete;
  ReceiveStream(ReceiveStream &&) = delete;
  ReceiveStream &operator=(ReceiveStream &&) = delete;

  [[nodiscard]] device::Result<void> open(Setup const &setup) RFBENCH_PRE(!is_open());
  // A new clock: nothing from before the activation is compared or carried.
  [[nodiscard]] device::Result<void> activate() RFBENCH_PRE(is_open());
  [[nodiscard]] device::Result<void> deactivate();
  [[nodiscard]] device::Result<void> close();
  [[nodiscard]] bool is_open() const { return handle != nullptr; }
  [[nodiscard]] bool active() const { return running; }

  void resize(std::size_t block_size, std::size_t channels) RFBENCH_PRE(channels >= 1 && channels <= 2);
  // A new run: its time starts at 0.
  void restart();
  // What was received before now is dropped.
  void retuned();
  // Nothing when `proceed`, asked before every read, says no.
  [[nodiscard]] device::Result<std::optional<Block>> read_block(Holes holes, std::function<bool()> const &proceed)
      RFBENCH_PRE(is_open() && block > 0 && proceed != nullptr);
  [[nodiscard]] std::span<std::complex<float> const> samples(std::size_t slot) const RFBENCH_PRE(slot < buffers.size()) {
    return std::span{buffers[slot]}.first(block);
  }

  [[nodiscard]] std::size_t buffer() const { return buffer_length; }
  // A rate write left a buffer length of the module's own.
  void forget_buffer();
  // True at the second failed run in a row without a sample: an unplugged radio's handle stays dead when it is back.
  [[nodiscard]] bool lost();

private:
  // One entry per stream channel, the unused second one null.
  [[nodiscard]] std::array<void *, 2> pointers(std::size_t offset);
  [[nodiscard]] std::optional<Block> accept(StreamRead const &read, Holes holes);
  [[nodiscard]] Block hand_out(double jump_s);
  // The sample read behind a block becomes the first of the next.
  void carry_over();
  void drain_queue();
  // What the module's own buffers can still hold; 0 where they were made anew.
  [[nodiscard]] std::size_t queued_samples() const;
  // For a driver that reports neither a stream time nor an overflow: samples were lost when the delivered stream time falls
  // behind the host's clock for good.
  void count_by_host_clock(double read_s);

  Soapy &sdr;
  device::Clock const &clock;
  double const &rate;
  DriverProfile const &profile;
  std::string format;
  bool cs16 = false;

  void *handle = nullptr;
  bool running = false;
  bool module_queues = false;
  std::size_t buffer_length = 0;
  bool died = false; // the last read failed or stalled, and no sample came since
  int dead_runs = 0; // the runs that failed since then

  std::size_t block = 0;
  // block + 1 samples each: the last one shows where the block's last read ended.
  std::vector<std::vector<std::complex<float>>> buffers;
  std::vector<std::vector<std::int16_t>> wire; // CS16: interleaved I/Q
  std::size_t fill = 0;
  bool carried = false; // the block is handed out, the sample behind it is not moved yet

  double time_s = 0; // of the next block
  bool gap_pending = false;
  long long expected_ns = 0; // of the next read
  bool have_stream_time = false;
  // For a driver without a stream time.
  std::optional<std::chrono::steady_clock::time_point> host_origin;
  double host_stream_s = 0; // stream time delivered since the origin
  double host_least_lag_s = 0;
  std::size_t stale_samples = 0; // to drop, of a driver without a stream time
  long long stale_before_ns = 0; // drop the reads before this stream time
};

} // namespace rfbench::plugins::soapy

#endif
