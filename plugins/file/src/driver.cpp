#include <algorithm>
#include <chrono>
#include <utility>

#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/file/file_device.hpp"

namespace rfbench::plugins::file {

using namespace rfbench::device;

FileDriver::FileDriver() : FileDriver(user_data_directory("recordings")) {}

FileDriver::FileDriver(std::filesystem::path recordings) : directory(std::move(recordings)) {}

std::string_view FileDriver::name() const { return "file"; }

std::vector<Found> FileDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  if(std::chrono::steady_clock::now() >= context.deadline) {
    return found;
  }
  for(auto const &name : list_recordings(directory)) {
    std::string const address = recording_address(name);
    found.push_back(Found{
        .address = address, .label = "Recording " + name, .serial = "", .in_use = std::ranges::contains(context.open, address), .role = "recording"});
  }
  return found;
}

Result<std::unique_ptr<Device>> FileDriver::open(std::string_view address, [[maybe_unused]] Host &host, [[maybe_unused]] Progress &progress) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(!parsed->options.empty()) {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "file: an address takes no options", .id = ""});
  }
  auto recording = read_recording(directory, parsed->locator);
  if(!recording.has_value()) {
    return std::unexpected(Error{.code = recording.error().code, .message = "file: " + parsed->locator + ": " + recording.error().message, .id = ""});
  }
  return make_file_device(std::move(*recording), parsed->locator);
}

} // namespace rfbench::plugins::file
