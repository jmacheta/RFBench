// The views of an IQ stream over time: the computed streams of a schema and the processor from IQ blocks to their frames.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

namespace rfbench::measure {

// The analog demodulation of a capture.
enum class Demod : std::uint8_t { off, am, fm, pm };

// The names of the demodulations, in the order of Demod.
inline constexpr std::array<std::string_view, 4> demod_ids = {"off", "am", "fm", "pm"};

// The numbers of a demodulated capture, as the frames' `info` names them after `demod.`.
inline constexpr std::array<std::string_view, 9> demod_result_ids = {"peak_pos",      "peak_neg",      "half_peak", "rms", "rate",
                                                                     "carrier_error", "carrier_power", "sinad",     "thd"};

// The settings of one computed capture; a value outside what the sample rate allows is brought into it.
struct IqViewSpec {
  double span = 0;      // s of one capture; 0: 5 ms
  double offset = 0;    // Hz from the stream's center, where the channel filter sits
  double bandwidth = 0; // Hz of the channel filter, which decimates with it; 0: no filter, the full rate

  Demod demod = Demod::off;
  double low_pass = 0;     // Hz of the post-detection low-pass; 0: off
  double high_pass = 0;    // Hz of the post-detection high-pass; 0: off
  double deemphasis = 0;   // s of the FM de-emphasis; 0: off
  std::string source = {}; // the IQ stream's channel the views are taken from; "" or one it does not carry: the first

  bool operator==(IqViewSpec const &other) const = default;
};

/**
 * Appends, for every `iq` stream of a schema whose device tags `iq.center` and `iq.sample_rate`, the trace streams
 * `<id>.time`, `<id>.constellation`, `<id>.demod` (the demodulated signal over time), `<id>.audio` (its spectrum) and
 * `<id>.ccdf` (how often the power is how far above its average) with that stream as their `source`.
 *
 * @param schema the device's schema, with no computed views yet
 */
void add_iq_view_streams(device::Schema &schema);

// Computes the time and constellation frames of one channel of one IQ stream with one set of settings; not thread safe.
class IqView {
public:
  // The streams that cost extra and are computed only while somebody takes them.
  struct Wanted {
    bool demod = true; // `<stream>.demod` and `<stream>.audio`
    bool ccdf = true;
  };

  explicit IqView(IqViewSpec spec);
  IqView(IqView &&) noexcept;
  IqView &operator=(IqView &&) noexcept;
  ~IqView();

  /**
   * Takes one IQ block. A gap, a jump in `sequence` and a change of the settings sequence, the sample rate, the center
   * or the channel set restart the capture: it never bridges them.
   *
   * @param block a frame of the IQ stream
   * @param schema the device's schema, for the tags of the provenance
   * @param wanted a capture completes without the streams that are not
   *
   * @return for every capture the block completed, at most 30 per second of stream time: the frame of `<stream>.time`,
   *         then the one of `<stream>.constellation`, with a demodulation `<stream>.demod` and `<stream>.audio`, and
   *         `<stream>.ccdf`
   */
  [[nodiscard]] std::vector<std::shared_ptr<device::Frame const>> add(device::Frame const &block, device::Schema const &schema, Wanted wanted);
  [[nodiscard]] std::vector<std::shared_ptr<device::Frame const>> add(device::Frame const &block, device::Schema const &schema);

  /** Says that blocks were dropped before the next one: the capture restarts and the next frame carries `gap`. */
  void drop();

private:
  struct State;
  std::unique_ptr<State> state;
};

} // namespace rfbench::measure
