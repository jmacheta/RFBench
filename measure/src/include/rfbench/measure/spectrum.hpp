// The spectrum of an IQ stream: the computed trace stream of a schema and the processor from IQ blocks to trace frames.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

namespace rfbench::measure {

enum class SpectrumWindow { rectangle, hann, blackman_harris, flat_top };
enum class SpectrumDetector { average, peak }; // how the FFTs of one update combine: power mean or maximum per bin

// The settings of one computed spectrum.
struct SpectrumSpec {
  double rbw = 0; // Hz, the noise bandwidth of the window; 0: automatic (4096 points over the sample rate)
  SpectrumWindow window = SpectrumWindow::blackman_harris;
  SpectrumDetector detector = SpectrumDetector::average;

  bool operator==(SpectrumSpec const &other) const = default;
};

/**
 * Appends, for every `iq` stream of a schema whose device tags `iq.center` and `iq.sample_rate`, the trace stream
 * `<id>.spectrum` with that stream as its `source`.
 *
 * @param schema the device's schema, with no computed streams yet
 */
void add_spectrum_streams(device::Schema &schema);

/**
 * The schema layer 2 reads a computed spectrum frame with: the device's, ahead of it the parameters that tag the
 * spectrum's RBW, ENBW ratio and detector in its provenance.
 *
 * @param schema the device's schema
 *
 * @return the extended schema
 */
[[nodiscard]] device::Schema spectrum_schema(device::Schema const &schema);

// Computes the spectrum trace frames of one IQ stream with one set of settings; not thread safe.
class IqSpectrum {
public:
  explicit IqSpectrum(SpectrumSpec spec);
  IqSpectrum(IqSpectrum &&) noexcept;
  IqSpectrum &operator=(IqSpectrum &&) noexcept;
  ~IqSpectrum();

  /**
   * Takes one IQ block. A gap, a jump in `sequence` and a change of the settings sequence, the sample rate, the center
   * or the channel set restart the computation: samples are never mixed across them.
   *
   * @param block a frame of the IQ stream
   * @param schema the device's schema, for the tags of the provenance
   *
   * @return the spectrum frames the block completed, at most 30 per second of stream time; their `stream` is
   *         `<block's stream>.spectrum`
   */
  [[nodiscard]] std::vector<std::shared_ptr<device::Frame const>> add(device::Frame const &block,
                                                                      device::Schema const &schema);

  /** Says that blocks were dropped before the next one: the computation restarts and the next frame carries `gap`. */
  void drop();

private:
  struct State;
  std::unique_ptr<State> state;
};

} // namespace rfbench::measure
