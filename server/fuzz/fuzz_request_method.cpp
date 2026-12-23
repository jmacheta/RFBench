// Fuzz target: a request with a method picked by the first byte from the protocol's list, and params the rest of the
// input parses to as JSON (an object, else no params). It gets past the JSON envelope to the method handlers.
#include "rfbench/server/device_manager.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef RFBENCH_FUZZ_PLUGINS
#error "RFBENCH_FUZZ_PLUGINS must name the directory of the sim plugin module"
#endif

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;

constexpr int inputs_per_manager = 2000;

// The protocol's methods, with the device and measure requests the layer-2 parsers read.
constexpr std::array<std::string_view, 21> methods{"hello",
                                                   "devices.discover",
                                                   "devices.list",
                                                   "device.open",
                                                   "device.close",
                                                   "device.watch",
                                                   "device.unwatch",
                                                   "device.take_control",
                                                   "device.release_control",
                                                   "device.read",
                                                   "device.write",
                                                   "device.run",
                                                   "operation.cancel",
                                                   "measure.set",
                                                   "measure.reset",
                                                   "measure.store",
                                                   "measure.clear",
                                                   "measure.save",
                                                   "measure.load",
                                                   "device.wait",
                                                   "device.unknown"};

std::unique_ptr<DeviceManager> make_manager() {
  auto manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_FUZZ_PLUGINS}, std::vector<std::string>{});
  ClientId const client = manager->connect();
  manager->request(client, nlohmann::json{{"id", 1}, {"method", "hello"}, {"params", {{"client", "fuzz"}, {"protocol", 1}}}});
  manager->request(client, nlohmann::json{{"id", 2}, {"method", "device.open"}, {"params", {{"address", "sim:analyzer"}}}});
  return manager;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  static std::unique_ptr<DeviceManager> manager;
  static int inputs = 0;
  if(!manager || inputs++ == inputs_per_manager) {
    manager.reset();
    manager = make_manager();
    inputs = 0;
  }
  if(size == 0) {
    return 0;
  }
  auto params = nlohmann::json::parse(std::string_view(text.data() + 1, size - 1), nullptr, false);
  if(!params.is_object()) {
    params = nlohmann::json::object();
  }
  ClientId const client = manager->connect();
  manager->request(client, nlohmann::json{{"id", 0}, {"method", "hello"}, {"params", {{"client", "fuzz"}, {"protocol", 1}}}});
  manager->request(client, nlohmann::json{{"id", 1}, {"method", methods[data[0] % methods.size()]}, {"params", params}});
  manager->disconnect(client);
  return 0;
}
