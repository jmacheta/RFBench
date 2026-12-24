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

// The device of the file plugin. Every method runs on the runner's one thread.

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
  // Sleeps until the next block is due; returns why acquire ends, none when it goes on.
  device::StopReason wait_until_due(device::Sink &sink) const;
  [[nodiscard]] device::Values all_values() const;
  // The capture segment the sample lies in.
  [[nodiscard]] std::size_t segment_of(std::uint64_t sample) const;
  [[nodiscard]] std::uint64_t segment_end(std::size_t segment) const;
  // The time of a sample from the start of the file, lost samples not counted, and back.
  [[nodiscard]] double time_of(std::uint64_t sample) const;
  [[nodiscard]] std::uint64_t sample_at(double seconds) const;
  // Takes over the centre and rate of the segment the position is in; returns the values that changed with it.
  [[nodiscard]] device::Values follow_segment();
  // Reads `count` samples of every channel at the position as complex floats, interleaved as in the file; full scale is 1.
  [[nodiscard]] std::optional<std::vector<std::complex<float>>> read_samples(std::size_t count);
  // Puts the played channels of the interleaved samples into the frame.
  void add_channels(device::Frame &frame, std::vector<std::complex<float>> samples) const;
  // The recording's channels that are played, by index.
  [[nodiscard]] std::vector<std::size_t> played() const;

  device::SigmfRecording recording;
  std::vector<double> starts; // the time of each capture segment's first sample
  std::string label;
  std::ifstream data;
  std::uint64_t position = 0;    // the next sample to deliver
  std::string receiver = "both"; // the channel played ("rx1", ...) or all of them; only of a recording of several
  double center = 0;
  double rate = 0;
  bool loop = true;
  bool continuous = true;
  std::uint64_t single_left = 0; // samples a single sweep still delivers
  std::uint64_t settings_sequence = 1;
  std::chrono::steady_clock::time_point due;           // when the next block is due
  std::chrono::steady_clock::time_point next_position; // when the position is reported again
};

} // namespace rfbench::plugins::file

#endif
