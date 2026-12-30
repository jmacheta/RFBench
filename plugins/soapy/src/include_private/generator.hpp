#ifndef RFBENCH_PLUGIN_SOAPY_GENERATOR_HPP
#define RFBENCH_PLUGIN_SOAPY_GENERATOR_HPP

#include <atomic>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "rfbench/device/device.hpp"

#include "rfbench/plugins/soapy/soapy_api.hpp"
#include "rfbench/transport/contract.hpp"

// The output is off unless switched on, and every way it can end switches it off.

namespace rfbench::plugins::soapy {

// A stream that moves no sample for this long is dead.
constexpr auto stall_limit = std::chrono::seconds(2);

enum class Waveform { cw, am, fm, two_tone };

// The offset is from the TX LO, the depth 0..1, the amplitude a peak with full scale 1.0.
struct Modulation {
  Waveform waveform = Waveform::cw;
  double offset_hz = 100e3;
  double rate_hz = 1e3;
  double depth = 0.5;
  double deviation_hz = 5e3;
  double spacing_hz = 10e3;
  double amplitude = 0.5;

  // From the TX LO.
  [[nodiscard]] double reach_hz() const;
};

// 32-bit phase accumulators over one sine table: the phase never drifts and a new block continues the last.
class WaveformSource {
public:
  // The phases stay, so a change does not jump.
  void set(Modulation const &wanted, double sample_rate) RFBENCH_PRE(sample_rate > 0);
  // An empty one returns to the modulation.
  void repeat(std::vector<std::complex<float>> samples);
  void fill(std::span<std::complex<float>> block) RFBENCH_PRE(period.empty() || position < period.size());

private:
  Modulation modulation;
  std::uint32_t carrier = 0;
  std::uint32_t modulator = 0;
  std::uint32_t carrier_step = 0;
  std::uint32_t modulator_step = 0;
  double deviation_step = 0;
  std::vector<std::complex<float>> period; // empty: the modulation
  std::size_t position = 0;
};

// One tone for every bin first…last of the receiver's `size`-point FFT, counted like the shifted spectrum (size / 2 is its LO).
// The TX LO stands first + last - size bins above the receiver's, so the tones are mirrored around it: what leaks from the
// transmitter's baseband lands outside the bins read.
struct Comb {
  std::size_t first = 0;
  std::size_t last = 0;
  std::size_t size = 0;

  bool operator==(Comb const &) const = default;

  [[nodiscard]] double lo_offset_hz(double sample_rate) const {
    return size == 0 ? 0 : (static_cast<double>(first + last) - static_cast<double>(size)) * sample_rate / static_cast<double>(size);
  }
};

// Equal levels and quadratic (Newman) phases: a chirp whose crest factor stays low.
[[nodiscard]] std::vector<std::complex<float>> comb_samples(Comb const &comb, double amplitude)
    RFBENCH_PRE(amplitude >= 0 && amplitude <= 1 && comb.first <= comb.last && comb.last < comb.size);

[[nodiscard]] std::vector<std::string> unique_ids(std::vector<std::string> const &names);

class Generator {
public:
  // Set where writing the TX LO moves the receiver's; called after every such write.
  std::function<device::Result<void>()> retune_receiver;

  explicit Generator(Soapy &sdr) : sdr(sdr) {}
  ~Generator() { (void)off(); }
  Generator(Generator const &) = delete;
  Generator &operator=(Generator const &) = delete;
  Generator(Generator &&) = delete;
  Generator &operator=(Generator &&) = delete;

  // False without a TX channel. Writes nothing.
  [[nodiscard]] bool read_capabilities();

  /** For a transmitter a killed process left on. Setting up and closing a TX stream makes SoapyPlutoSDR power the TX LO down. */
  [[nodiscard]] device::Result<void> power_down();

  void add_to_schema(device::Schema &schema) const;
  // monostate for an id the generator does not carry.
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  // Not for generator.output. While the output is on the change goes to the device at once.
  [[nodiscard]] device::WriteResult write(device::Id const &id, device::Value const &value);

  // The output follows the receiver's stepped sweep, a tone on every bin read.
  [[nodiscard]] bool is_tracking() const { return tracking; }
  // The output is switched off first.
  [[nodiscard]] device::Result<void> set_tracking(bool wanted);
  // Held while off. A running output moves at once, and switches off when the device refuses.
  void track(double receiver_lo, Comb const &wanted);

  [[nodiscard]] bool is_on() const { return on && !faulted.load(); }
  // An off that failed is not off.
  [[nodiscard]] bool reads_on() const { return is_on() || stuck.load(); }

  /** The gain is set and read back while no stream runs. Any failure leaves the output off. */
  [[nodiscard]] device::Result<void> switch_on(double sample_rate);

  /**
   * Sends nothing when nothing was switched on since the last successful off. A failed off keeps the output reading on, and
   * the next off tries again.
   */
  [[nodiscard]] device::Result<void> off();

  // Nothing when it can.
  [[nodiscard]] std::optional<std::string> refusal(double sample_rate) const { return refusal(modulation, sample_rate); }

  /** The chip measures its LO leakage and image at the present settings and cancels them; only while the output is on. */
  [[nodiscard]] device::Result<void> calibrate(double bandwidth_hz);

  // Around a change of the receive rate or a TX setting: the thread stops writing, the stream stays.
  void pause();
  // Writes the sample rate to the TX side again; switches off when that fails.
  [[nodiscard]] device::Result<void> resume(double sample_rate);

  [[nodiscard]] std::uint64_t underruns() const { return underrun_count.load(); }
  // Why the output switched itself off, or could not be switched off.
  [[nodiscard]] std::string fault() const;

private:
  [[nodiscard]] std::optional<std::string> refusal(Modulation const &wanted, double sample_rate) const;
  void load_source();
  [[nodiscard]] device::Result<void> start(double sample_rate);
  [[nodiscard]] device::Result<void> set_rate(double sample_rate);
  [[nodiscard]] device::Result<void> set_gain(std::size_t element);
  [[nodiscard]] device::Result<void> set_lo();
  // Every step runs; the first failure is returned.
  [[nodiscard]] device::Result<void> shut_down();
  [[nodiscard]] device::Result<void> settle(device::Result<void> done);
  void launch() RFBENCH_PRE(!thread.joinable() && stream != nullptr);
  void run(std::stop_token const &stop);
  void fail(std::string message);
  [[nodiscard]] double lo_hz() const { return tracking ? tracked_lo_hz + comb.lo_offset_hz(rate) : frequency_hz - modulation.offset_hz; }

  // The output is switched off first.
  [[nodiscard]] device::WriteResult select_channel(std::string const &wanted);

  Soapy &sdr;
  std::size_t num_channels = 0;
  std::size_t channel = 0;

  std::vector<SoapyRange> frequency_range;
  std::vector<SoapyRange> bandwidth_range;
  std::vector<std::string> elements;
  std::vector<std::string> element_ids;
  std::vector<SoapyRange> element_ranges;
  std::vector<std::string> antennas;
  std::vector<std::string> antenna_ids;

  double frequency_hz = 0; // the TX LO plus the offset
  Modulation modulation;
  double level_dbfs = -6;
  std::vector<double> gains; // one per element, the lowest at open
  std::string antenna;
  double bandwidth = 0;
  bool tracking = false;
  double tracked_lo_hz = 0;
  Comb comb;

  bool on = false;
  bool touched = false; // a TX setting or stream of ours may be on the device
  void *stream = nullptr;
  double rate = 0; // as the device reports it
  WaveformSource source;
  std::atomic<bool> faulted{false};
  std::atomic<bool> stuck{false}; // the last shut_down() failed
  std::atomic<std::uint64_t> underrun_count{0};
  mutable std::mutex fault_mutex;
  std::string fault_message;
  std::jthread thread; // last: joined before what it uses goes away
};

} // namespace rfbench::plugins::soapy

#endif
