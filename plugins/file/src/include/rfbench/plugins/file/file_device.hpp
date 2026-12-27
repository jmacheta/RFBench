#ifndef RFBENCH_PLUGIN_FILE_DEVICE_HPP
#define RFBENCH_PLUGIN_FILE_DEVICE_HPP

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/sigmf.hpp"

// Playback of IQ recordings: every recording of a directory is a device that delivers its samples as an iq stream in
// real time.

namespace rfbench::plugins::file {

/**
 * Creates the device that plays one recording.
 *
 * @param recording the recording, as read_recording gave it
 * @param name the recording's name, for the label
 *
 * @return the device, or why the recording cannot be played
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> make_file_device(device::SigmfRecording recording, std::string const &name);

// The driver of the file plugin: discover lists the recordings, open takes "file:<name>".
class FileDriver final : public device::Driver {
public:
  // The recordings of the user's data directory, where the server records to.
  FileDriver();
  // The recordings of another directory.
  explicit FileDriver(std::filesystem::path recordings);

  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;

private:
  std::filesystem::path directory;
};

} // namespace rfbench::plugins::file

#endif
