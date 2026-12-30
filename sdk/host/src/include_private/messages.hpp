#ifndef RFBENCH_HOST_MESSAGES_HPP
#define RFBENCH_HOST_MESSAGES_HPP

// What the server and a plugin host say to each other. The readers throw on a message that does not say it.

#include <functional>
#include <span>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"

namespace rfbench::host {

struct Malformed : std::runtime_error {
  using std::runtime_error::runtime_error;
};

/** An enum travels as its number; `last` is its highest. */
template <class E> [[nodiscard]] E enum_from(nlohmann::json const &number, E last) {
  auto const value = number.get<int>();
  if(value < 0 || value > static_cast<int>(last)) {
    throw Malformed{"an unknown value"};
  }
  return static_cast<E>(value);
}

[[nodiscard]] device::Error error_from_json(nlohmann::json const &object);

[[nodiscard]] nlohmann::json context_to_json(device::DiscoveryContext const &context);
[[nodiscard]] device::DiscoveryContext context_from_json(nlohmann::json const &object);

[[nodiscard]] nlohmann::json found_to_json(std::vector<device::Found> const &found);
[[nodiscard]] std::vector<device::Found> found_from_json(nlohmann::json const &list);

[[nodiscard]] nlohmann::json report_to_json(device::WriteReport const &report);
/** `parameters` gives the types of the values; it is asked once, after the reader knows whether the schema changed. */
[[nodiscard]] device::WriteReport report_from_json(nlohmann::json const &object,
                                                   std::function<std::span<device::Parameter const>(bool schema_changed)> const &parameters);

} // namespace rfbench::host

#endif
