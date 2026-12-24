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

// The transmit side of the SDR: the generator's settings, its waveform and the thread that writes it to the TX stream.
// The output is off unless switched on, and every way it can end switches it off.

namespace rfbench::plugins::soapy {

// A stream that moves no sample for this long is dead.
constexpr auto stall_limit = std::chrono::seconds(2);

enum class Waveform { cw, am, fm, two_tone };

// The modulation of one waveform: the carrier's offset from the TX LO, the modulating rate (the half spacing of two
// tones), the AM depth 0..1, the FM deviation and the peak amplitude (full scale 1.0).
struct Modulation {
  Waveform waveform = Waveform::cw;
  double offset_hz = 100e3;
  double rate_hz = 1e3;
  double depth = 0.5;
  double deviation_hz = 5e3;
  double spacing_hz = 10e3;
  double amplitude = 0.5;

  // The farthest the waveform reaches from the TX LO.
  [[nodiscard]] double reach_hz() const;
};

// A phase-continuous baseband source: a carrier oscillator and a modulating one, both 32-bit phase accumulators over one
// sine table, so the phase never drifts and a new block continues the last.
class WaveformSource {
public:
  // Takes the modulation at a sample rate; the phases stay, so a change does not jump.
  void set(Modulation const &wanted, double sample_rate);
  // Takes a periodic waveform that fill() repeats instead of the modulation; an empty one returns to the modulation.
  void repeat(std::vector<std::complex<float>> samples);
  void fill(std::span<std::complex<float>> block);

private:
  Modulation modulation;
  std::uint32_t carrier = 0;
  std::uint32_t modulator = 0;
  std::uint32_t carrier_step = 0;
  std::uint32_t modulator_step = 0;
  std::vector<std::complex<float>> period; // the repeated waveform; empty: the modulation
  std::size_t position = 0;
};

// The tracking generator's waveform: one tone for every bin first…last of the receiver's `size`-point FFT, counted like
// the shifted spectrum (size / 2 is its LO), over one period of `size` samples. The transmitter's LO stands first + last
// - size bins above the receiver's, so it sends the tones mirrored around its own LO: what leaks from its baseband into
// the receiver's lands outside the bins read, where it cannot add to the tones with a phase that changes at every retune.
struct Comb {
  std::size_t first = 0;
  std::size_t last = 0;
  std::size_t size = 0;

  bool operator==(Comb const &) const = default;

  // The TX LO above the RX LO, at a sample rate.
  [[nodiscard]] double lo_offset_hz(double sample_rate) const {
    return size == 0 ? 0 : (static_cast<double>(first + last) - static_cast<double>(size)) * sample_rate / static_cast<double>(size);
  }
};

// The transmitted samples of the comb at a peak amplitude: the tones have equal levels and quadratic (Newman) phases, a periodic chirp
// whose crest factor stays low.
[[nodiscard]] std::vector<std::complex<float>> comb_samples(Comb const &comb, double amplitude);

// Device-name lists as unique parameter ids.
[[nodiscard]] std::vector<std::string> unique_ids(std::vector<std::string> const &names);

class Generator {
public:
  // Set where writing the TX LO moves the receiver's: it writes the receiver's LO again, after every write of the TX LO.
  std::function<device::Result<void>()> retune_receiver;

  // The device outlives the generator.
  explicit Generator(Soapy &sdr) : sdr(sdr) {}
  ~Generator() { (void)off(); }
  Generator(Generator const &) = delete;
  Generator &operator=(Generator const &) = delete;
  Generator(Generator &&) = delete;
  Generator &operator=(Generator &&) = delete;

  // Reads what the driver offers on TX channel 0; reads only. False when the device has no TX channel.
  [[nodiscard]] bool read_capabilities();

  /**
   * Switches off a transmitter a killed process left on: the gain lowest, then a TX stream set up and closed, which
   * makes SoapyPlutoSDR power the TX LO down.
   */
  [[nodiscard]] device::Result<void> power_down();

  void add_to_schema(device::Schema &schema) const;
  // The value of a "generator." id; monostate for one the generator does not carry.
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  // One entry of a write, other than generator.output. While the output is on the change goes to the device at once.
  [[nodiscard]] device::WriteResult write(device::Id const &id, device::Value const &value);

  // Tracking: the output follows the receiver's stepped sweep, a tone on every bin read.
  [[nodiscard]] bool is_tracking() const { return tracking; }
  // Switches between tracking and the fixed carrier; the output is switched off first.
  [[nodiscard]] device::Result<void> set_tracking(bool wanted);
  // The tracked step: the receiver's LO and the bins read. Held while off; a running output moves at once, and switches
  // off when the device refuses, which generator.fault says.
  void track(double receiver_lo, Comb const &wanted);

  // The transmit side runs.
  [[nodiscard]] bool is_on() const { return on && !faulted.load(); }
  // What generator.output reads: an off that failed is not off.
  [[nodiscard]] bool reads_on() const { return is_on() || stuck.load(); }

  /**
   * Switches the output on at a sample rate: the LO, the bandwidth and the gain are set and the gain read back while no
   * stream runs, then the stream starts. Any failure leaves the output off.
   *
   * @param sample_rate the rate the receiver runs at, which the TX side takes too
   */
  [[nodiscard]] device::Result<void> switch_on(double sample_rate);

  /**
   * Switches the output off: the thread joined, the gain lowest, the stream deactivated and closed. Sends nothing when
   * the output was never switched on since the last successful off. A failed off keeps the output reading on, says so
   * in the fault and in the error, and the next off tries again.
   */
  [[nodiscard]] device::Result<void> off();

  // Why the output cannot run at this sample rate; nothing when it can.
  [[nodiscard]] std::optional<std::string> refusal(double sample_rate) const { return refusal(modulation, sample_rate); }

  // Around a change of the receive rate or a TX setting: the thread stops writing, the stream stays.
  void pause();
  // Writes the sample rate to the TX side again and continues; switches off when that fails.
  [[nodiscard]] device::Result<void> resume(double sample_rate);

  [[nodiscard]] std::uint64_t underruns() const { return underrun_count.load(); }
  // Why the output switched itself off, or why it could not be switched off; empty otherwise.
  [[nodiscard]] std::string fault() const;

private:
  [[nodiscard]] std::optional<std::string> refusal(Modulation const &wanted, double sample_rate) const;
  // Hands the source what it sends: the modulation, or the comb while tracking.
  void load_source();
  [[nodiscard]] device::Result<void> start(double sample_rate);
  [[nodiscard]] device::Result<void> set_rate(double sample_rate);
  [[nodiscard]] device::Result<void> set_gain(std::size_t element);
  [[nodiscard]] device::Result<void> set_lo();
  // The gain lowest, the stream deactivated and closed: every step runs, the first failure is returned.
  [[nodiscard]] device::Result<void> shut_down();
  // Takes the outcome of a shut_down(); a failed one comes back with the message the fault carries.
  [[nodiscard]] device::Result<void> settle(device::Result<void> done);
  void launch();
  void run(std::stop_token const &stop);
  void fail(std::string message);
  [[nodiscard]] double lo_hz() const { return tracking ? tracked_lo_hz + comb.lo_offset_hz(rate) : frequency_hz - modulation.offset_hz; }

  Soapy &sdr;

  // What the driver offers
  std::vector<SoapyRange> frequency_range;
  std::vector<SoapyRange> bandwidth_range;
  std::vector<std::string> elements;
  std::vector<std::string> element_ids;
  std::vector<SoapyRange> element_ranges;
  std::vector<std::string> antennas;
  std::vector<std::string> antenna_ids;

  // The settings, held here and written when the output is on
  double frequency_hz = 0; // the carrier: the TX LO plus the offset
  Modulation modulation;
  double level_dbfs = -6;
  std::vector<double> gains; // one per element, the lowest at open
  std::string antenna;
  double bandwidth = 0;
  bool tracking = false;
  double tracked_lo_hz = 0;
  Comb comb;

  // The running output
  bool on = false;
  bool touched = false; // a TX setting or stream of ours may be on the device
  void *stream = nullptr;
  double rate = 0; // the TX sample rate the device reports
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
