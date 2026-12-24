// The views of an IQ stream over time: the computed streams of a schema and the processor from IQ blocks to their frames.
#pragma once

#include <memory>
#include <vector>

#include "rfbench/device/device.hpp"

namespace rfbench::measure {

// The settings of one computed capture; a value outside what the sample rate allows is brought into it.
struct IqViewSpec {
  double span = 0;      // s of one capture; 0: 5 ms
  double offset = 0;    // Hz from the stream's center, where the channel filter sits
  double bandwidth = 0; // Hz of the channel filter, which decimates with it; 0: no filter, the full rate

  bool operator==(IqViewSpec const &other) const = default;
};

/**
 * Appends, for every `iq` stream of a schema whose device tags `iq.center` and `iq.sample_rate`, the trace streams
 * `<id>.time` and `<id>.constellation` with that stream as their `source`.
 *
 * @param schema the device's schema, with no computed views yet
 */
void add_iq_view_streams(device::Schema &schema);

// Computes the time and constellation frames of the first channel of one IQ stream with one set of settings; not thread safe.
class IqView {
public:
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
   *
   * @return for every capture the block completed, at most 30 per second of stream time: the frame of `<stream>.time`,
   *         then the one of `<stream>.constellation`
   */
  [[nodiscard]] std::vector<std::shared_ptr<device::Frame const>> add(device::Frame const &block, device::Schema const &schema);

  /** Says that blocks were dropped before the next one: the capture restarts and the next frame carries `gap`. */
  void drop();

private:
  struct State;
  std::unique_ptr<State> state;
};

} // namespace rfbench::measure
