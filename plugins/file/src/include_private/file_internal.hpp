#ifndef RFBENCH_PLUGIN_FILE_INTERNAL_HPP
#define RFBENCH_PLUGIN_FILE_INTERNAL_HPP

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/plugins/file/file_device.hpp"
#include "rfbench/transport/contract.hpp"

// Every method runs on the runner's one thread.

namespace rfbench::plugins::file {

class FileDevice final : public device::Device {
public:
  FileDevice(device::SigmfRecording opened, std::string const &name, std::ifstream file);

  device::Schema schema() override;
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // Returns why acquire ends, none when it goes on.
  device::StopReason wait_until_due(device::Sink &sink) const;
  void report_position(device::Sink &sink);
  void correct_position(std::vector<device::WriteResult> &results) const;
  void seek(std::uint64_t sample) RFBENCH_PRE(sample <= recording.samples);
  /** At the end: goes back to the start, or without `loop` stops and returns false. */
  bool start_over(device::Sink &sink);
  [[nodiscard]] device::Values all_values() const;
  [[nodiscard]] std::size_t segment_of(std::uint64_t sample) const RFBENCH_POST(out : out < recording.info.captures.size());
  [[nodiscard]] std::uint64_t segment_end(std::size_t segment) const RFBENCH_PRE(segment < recording.info.captures.size());
  // From the start of the file, lost samples not counted.
  [[nodiscard]] double time_of(std::uint64_t sample) const RFBENCH_PRE(sample <= recording.samples);
  [[nodiscard]] std::uint64_t sample_at(double seconds) const RFBENCH_PRE(std::isfinite(seconds) && seconds >= 0);
  // Returns the values that changed.
  [[nodiscard]] device::Values follow_segment();
  // Interleaved as in the file; full scale is 1.
  [[nodiscard]] std::optional<std::vector<std::complex<float>>> read_samples(std::size_t count)
      RFBENCH_PRE(count > 0 && count <= recording.samples - position);
  void add_channels(device::Frame &frame, std::vector<std::complex<float>> samples) const;
  [[nodiscard]] std::vector<std::size_t> played() const;
  [[nodiscard]] std::string receiver_choice() const;
  void choose_receiver(std::string_view choice);
  // The block at `position`, which moves past it.
  [[nodiscard]] device::Result<device::Frame> next_block() RFBENCH_PRE(position < recording.samples);

  device::SigmfRecording recording;
  std::vector<double> starts; // the time of each capture segment's first sample
  std::string label;
  std::ifstream data;
  std::uint64_t position = 0;
  std::uint64_t reported_position = 0;
  bool jumped = false;                 // by a seek or the loop: the next frame does not follow the one before
  std::optional<std::size_t> receiver; // the one channel played, or all of them; only of a recording of several
  double center = 0;
  double rate = 0;
  bool loop = true;
  bool continuous = true;
  std::uint64_t single_left = 0; // samples a single sweep still delivers
  std::uint64_t settings_sequence = 1;
  std::chrono::steady_clock::time_point due;
  std::chrono::steady_clock::time_point next_position;
};

} // namespace rfbench::plugins::file

#endif
