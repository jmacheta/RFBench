#include "soapy_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// Short enough that a close is seen within ~50 ms.
constexpr long read_timeout_us = 50000;

// The CF32 path is normalised to 1.0 and the CS16 path divides by the module's full scale, so one threshold covers both.
constexpr float clip_threshold = 0.99F;

// The plutosdr module's native RX full scale (SoapyPlutoSDR getNativeStreamFormat).
constexpr float cs16_full_scale = 2048.0F;

bool block_clips(std::span<std::complex<float> const> samples) {
  return std::ranges::any_of(
      samples, [](auto const &sample) { return std::abs(sample.real()) >= clip_threshold || std::abs(sample.imag()) >= clip_threshold; });
}

Code error_code_of(long result) {
  if(result == soapysdr_stream_error || result == soapysdr_corruption) {
    return Code::io_error;
  }
  if(result == soapysdr_not_supported) {
    return Code::unsupported;
  }
  return Code::device_error;
}

} // namespace

ReceiveStream::ReceiveStream(Soapy &sdr, Clock const &clock, double const &rate, DriverProfile const &profile, std::string format)
    : sdr(sdr), clock(clock), rate(rate), profile(profile), format(std::move(format)), cs16(this->format == "CS16") {}

ReceiveStream::~ReceiveStream() {
  if(handle != nullptr) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): the destructor ends the session; a failed deactivate has no caller to report to
    (void)sdr.deactivate_stream(handle);
    sdr.close_stream(handle);
  }
}

Result<void> ReceiveStream::open(Setup const &setup) {
  buffer_length = setup.buffer;
  stale_samples = 0;
  stale_before_ns = 0;
  fill = 0;
  carried = false;
  auto const opened = sdr.setup_stream(soapysdr_rx, format, setup.channels, setup.args);
  if(!opened.has_value()) {
    return std::unexpected(opened.error());
  }
  handle = *opened;
  return {};
}

Result<void> ReceiveStream::activate() {
  if(auto const activated = sdr.activate_stream(handle); !activated.has_value()) {
    return activated;
  }
  running = true;
  fill = 0;
  carried = false;
  have_stream_time = false;
  stale_samples = 0;
  stale_before_ns = 0;
  host_origin.reset();
  return {};
}

Result<void> ReceiveStream::deactivate() {
  if(!running) {
    return {};
  }
  if(auto const deactivated = sdr.deactivate_stream(handle); !deactivated.has_value()) {
    return deactivated;
  }
  running = false;
  return {};
}

Result<void> ReceiveStream::close() {
  if(handle == nullptr) {
    return {};
  }
  if(auto const deactivated = deactivate(); !deactivated.has_value()) {
    return deactivated;
  }
  sdr.close_stream(handle);
  handle = nullptr;
  return {};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): named at the one call
void ReceiveStream::resize(std::size_t block_size, std::size_t channels) {
  block = block_size;
  fill = 0;
  carried = false;
  buffers.assign(channels, std::vector<std::complex<float>>(block + 1));
  wire.assign(cs16 ? channels : 0, std::vector<std::int16_t>(2 * (block + 1)));
}

void ReceiveStream::restart() {
  fill = 0;
  carried = false;
  time_s = 0;
  gap_pending = false;
  have_stream_time = false; // the restarted run has a clock of its own
  host_origin.reset();
}

void ReceiveStream::forget_buffer() {
  if(buffer_length != 0) {
    buffer_length = stale_buffer;
  }
}

bool ReceiveStream::lost() {
  constexpr int lost_after = 2;
  return died && ++dead_runs >= lost_after;
}

void ReceiveStream::retuned() {
  if(!running) {
    return; // nothing is queued, and the next run starts anew
  }
  // Without a new run this one goes on, over a hole.
  gap_pending = true;
  time_s += rate > 0 && !carried ? static_cast<double>(fill) / rate : 0;
  fill = 0;
  carried = false;
  stale_samples = 0;
  stale_before_ns = 0;
  if(auto const now_ns = sdr.stream_time_ns(handle); now_ns.has_value()) {
    double const in_flight_s = rate > 0 ? static_cast<double>(profile.in_flight) / rate : 0;
    stale_before_ns = *now_ns + settle_ns + std::llround(in_flight_s * 1e9);
    return;
  }
  drain_queue();
  stale_samples = profile.in_flight + queued_samples();
}

std::size_t ReceiveStream::queued_samples() const {
  if(profile.stale_buffers == 0 || buffer_length == stale_buffer) {
    return 0;
  }
  // Without a length of ours, the module's own: 1/60 s, up to the next power of two.
  constexpr double module_buffers_per_second = 60;
  std::size_t const length = buffer_length != 0 ? buffer_length : std::bit_ceil(static_cast<std::size_t>(rate / module_buffers_per_second));
  return profile.stale_buffers * length;
}

// What arrived while the device was tuned. An error shows again at the next read.
void ReceiveStream::drain_queue() {
  for(std::size_t drained = 0; drained < profile.queue;) {
    std::array const buffs = pointers(0);
    StreamRead const read = sdr.read_stream(handle, buffs.data(), block, 0);
    if(read.result <= 0) {
      return;
    }
    drained += static_cast<std::size_t>(read.result);
  }
}

std::array<void *, 2> ReceiveStream::pointers(std::size_t offset) {
  auto const start_of = [&](std::size_t channel) -> void * {
    if(channel >= buffers.size()) {
      return nullptr;
    }
    return cs16 ? static_cast<void *>(wire[channel].data() + (2 * offset)) : static_cast<void *>(buffers[channel].data() + offset);
  };
  return {start_of(0), start_of(1)};
}

void ReceiveStream::carry_over() {
  for(auto &samples : buffers) {
    samples.front() = samples[block];
  }
  for(auto &raw : wire) {
    raw[0] = raw[2 * block];
    raw[1] = raw[(2 * block) + 1];
  }
  carried = false;
  fill = 1;
}

Result<std::optional<Block>> ReceiveStream::read_block(Holes holes, std::function<bool()> const &proceed) {
  auto progressed = clock.now();
  for(;;) {
    if(!proceed()) {
      return std::nullopt;
    }
    if(carried) {
      carry_over();
    }
    std::array const buffs = pointers(fill);
    StreamRead const read = sdr.read_stream(handle, buffs.data(), fill < block ? block - fill : 1, read_timeout_us);
    if(read.result == soapysdr_overflow) {
      // The stream clock starts anew, so the jump check does not count the same loss twice.
      gap_pending = true;
      fill = 0;
      have_stream_time = false;
      time_s += rate > 0 ? static_cast<double>(block) / rate : 0;
    }
    if(read.result == 0 || read.result == soapysdr_timeout || read.result == soapysdr_overflow) {
      if(clock.now() - progressed >= stall_limit) {
        died = true;
        return std::unexpected{Error{.code = Code::timeout, .message = "soapy: the RX stream delivers no samples", .id = ""}};
      }
      continue;
    }
    if(read.result < 0) {
      died = true;
      return std::unexpected{
          Error{.code = error_code_of(read.result), .message = "soapy: readStream failed with code " + std::to_string(read.result), .id = ""}};
    }
    progressed = clock.now();
    died = false;
    dead_runs = 0;
    if(auto const done = accept(read, holes); done.has_value()) {
      return done;
    }
  }
}

// A full block waits for one more sample: a driver fills a read over several packets and gives the time of the first only,
// so lost samples show where the next read starts.
std::optional<Block> ReceiveStream::accept(StreamRead const &read, Holes holes) {
  auto const count = static_cast<std::size_t>(read.result);
  double const read_s = rate > 0 ? static_cast<double>(count) / rate : 0;
  long long const half_sample_ns = rate > 0 ? static_cast<long long>(0.5e9 / rate) : 0;
  // A jump of more than half a sample means dropped samples; readStream never says so.
  bool const jumped = have_stream_time && read.has_time() && expected_ns > 0 && read.time_ns - expected_ns > half_sample_ns;
  double const jump_s = jumped ? static_cast<double>(read.time_ns - expected_ns) / 1e9 : 0;
  if(read.has_time()) {
    expected_ns = read.time_ns + static_cast<long long>(read_s * 1e9);
    have_stream_time = true;
  } else {
    count_by_host_clock(read_s);
  }
  bool const behind = fill == block; // this read is the sample behind a full block
  if(jumped && !behind) {
    gap_pending = true;
    time_s += jump_s;
  }
  if((read.has_time() && read.time_ns < stale_before_ns) || stale_samples > 0) {
    stale_samples -= std::min(stale_samples, count);
    time_s += gap_pending ? read_s : 0; // a new run starts after them
    fill = 0;
    return std::nullopt;
  }
  stale_before_ns = 0;
  if(behind) {
    carried = true;
    if(!jumped || holes == Holes::mark) {
      gap_pending = gap_pending || jumped;
      Block const done = hand_out(jump_s);
      gap_pending = jumped; // before or inside the sample behind: the next block does not join this one
      return done;
    }
    gap_pending = true;
    time_s += (static_cast<double>(block) / rate) + jump_s;
    carry_over();
    return std::nullopt;
  }
  if(jumped && fill > 0) { // no block holds the jump
    time_s += (static_cast<double>(fill) / rate) + read_s;
    fill = 0;
    return std::nullopt;
  }
  fill += count;
  if(fill < block || read.has_time()) {
    return std::nullopt;
  }
  fill = 0;
  return hand_out(0);
}

Block ReceiveStream::hand_out(double jump_s) {
  for(auto &&[samples, raw] : std::views::zip(buffers, wire)) {
    for(std::size_t const sample : iota(std::size_t{0}, block)) {
      samples[sample] =
          std::complex<float>(static_cast<float>(raw[2 * sample]) / cs16_full_scale, static_cast<float>(raw[(2 * sample) + 1]) / cs16_full_scale);
    }
  }
  Block done{.time_s = time_s, .gap = gap_pending, .clipped = false};
  for(std::size_t const slot : iota(std::size_t{0}, buffers.size())) {
    done.clipped = done.clipped || block_clips(samples(slot));
  }
  gap_pending = false;
  time_s += (rate > 0 ? static_cast<double>(block) / rate : 0) + jump_s;
  return done;
}

void ReceiveStream::count_by_host_clock(double read_s) {
  constexpr double loss_s = 0.25;    // above what the driver's and the link's buffers hold back (4 buffers of 1/60 s)
  constexpr double account_s = 60.0; // a fresh origin after this: the two clocks drift apart
  auto const now = clock.now();
  double const elapsed = host_origin.has_value() ? std::chrono::duration<double>(now - *host_origin).count() : account_s;
  if(elapsed >= account_s) {
    host_origin = now;
    host_stream_s = 0;
    host_least_lag_s = 0;
    return;
  }
  host_stream_s += read_s;
  double const lag = elapsed - host_stream_s;
  host_least_lag_s = std::min(host_least_lag_s, lag);
  if(lag - host_least_lag_s > loss_s) {
    gap_pending = true;
    time_s += lag - host_least_lag_s;
    host_origin.reset();
  }
}

} // namespace rfbench::plugins::soapy
