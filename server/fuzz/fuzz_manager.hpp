#ifndef RFBENCH_SERVER_FUZZ_MANAGER_HPP
#define RFBENCH_SERVER_FUZZ_MANAGER_HPP

#include "rfbench/server/device_manager.hpp"

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>

#include <nlohmann/json.hpp>

#ifndef RFBENCH_FUZZ_PLUGINS
#error "RFBENCH_FUZZ_PLUGINS must name the directory of the sim plugin module"
#endif

namespace rfbench::server::fuzz {

// The files a session writes; never the user's own data directory, whose recordings a request can delete.
inline std::filesystem::path empty_data_directory() {
  auto const data = std::filesystem::temp_directory_path() / ("rfbench_fuzz_" + std::to_string(getpid()));
  std::error_code ignored;
  std::filesystem::remove_all(data, ignored);
  setenv("XDG_DATA_HOME", data.c_str(), 1); // NOLINT(concurrency-mt-unsafe): no manager runs
  return data;
}

inline std::unique_ptr<DeviceManager> make_manager() {
  empty_data_directory();
  return std::make_unique<DeviceManager>(std::vector<std::filesystem::path>{RFBENCH_FUZZ_PLUGINS}, std::vector<std::string>{});
}

inline ClientId hello(DeviceManager &manager) {
  ClientId client = manager.connect();
  manager.request(client, nlohmann::json{{"id", 0}, {"method", "hello"}, {"params", {{"client", "fuzz"}, {"protocol", 2}}}});
  return client;
}

// With the sim analyzer open, so that a single request acts on a device.
inline std::unique_ptr<DeviceManager> make_manager_with_device() {
  auto manager = make_manager();
  manager->request(hello(*manager), nlohmann::json{{"id", 1}, {"method", "device.open"}, {"params", {{"address", "sim:analyzer"}}}});
  return manager;
}

} // namespace rfbench::server::fuzz

#endif
