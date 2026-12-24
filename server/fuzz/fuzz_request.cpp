// Fuzz target: the JSON text of one client request handed to DeviceManager::request, with the sim device open. The
// manager is rebuilt every few thousand inputs so that the devices the requests open do not pile up.
#include "rfbench/server/device_manager.hpp"

#include <nlohmann/json.hpp>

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

// A manager with the sim device open and controlled by a client, so that the requests act on a device.
std::unique_ptr<DeviceManager> make_manager() {
  auto manager = std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_FUZZ_PLUGINS}, std::vector<std::string>{});
  ClientId const client = manager->connect();
  manager->request(client, nlohmann::json{{"id", 1}, {"method", "hello"}, {"params", {{"client", "fuzz"}, {"protocol", 2}}}});
  manager->request(client, nlohmann::json{{"id", 2}, {"method", "device.open"}, {"params", {{"address", "sim:analyzer"}}}});
  return manager;
}

// Sends one request from a new client that said hello first.
void send(DeviceManager &manager, nlohmann::json const &request) {
  ClientId const client = manager.connect();
  manager.request(client, nlohmann::json{{"id", 0}, {"method", "hello"}, {"params", {{"client", "fuzz"}, {"protocol", 2}}}});
  manager.request(client, request);
  manager.disconnect(client);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  static std::unique_ptr<DeviceManager> manager;
  if(data == nullptr) { // the replay's end: the device threads stop before exit() destroys what they use
    manager.reset();
    return 0;
  }
  std::string const text(data, data + size); // the input as bytes of text
  static int inputs = 0;
  if(!manager || inputs++ == inputs_per_manager) {
    manager.reset();
    manager = make_manager();
    inputs = 0;
  }
  auto const request = nlohmann::json::parse(text, nullptr, false);
  if(request.is_discarded()) {
    return 0;
  }
  send(*manager, request);
  return 0;
}
