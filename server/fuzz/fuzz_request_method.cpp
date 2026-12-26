// Fuzz target: a request with a method picked by the first byte from the protocol's list, and params the rest of the
// input parses to as JSON (an object, else no params). It gets past the JSON envelope to the method handlers.
#include "fuzz_manager.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using rfbench::server::ClientId;
using rfbench::server::DeviceManager;

constexpr int inputs_per_manager = 2000;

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
    manager = rfbench::server::fuzz::make_manager_with_device();
    inputs = 0;
  }
  if(size == 0) {
    return 0;
  }
  auto params = nlohmann::json::parse(std::string_view(text.data() + 1, size - 1), nullptr, false);
  if(!params.is_object()) {
    params = nlohmann::json::object();
  }
  // The protocol's methods, one that is none, and one of them without a device
  static std::vector<std::string> const methods = [] {
    auto names = DeviceManager::methods();
    names.emplace_back("device.wait");
    names.emplace_back("device.unknown");
    return names;
  }();
  ClientId const client = rfbench::server::fuzz::hello(*manager);
  manager->request(client, nlohmann::json{{"id", 1}, {"method", methods[data[0] % methods.size()]}, {"params", params}});
  manager->disconnect(client);
  return 0;
}
