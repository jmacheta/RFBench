#ifndef RFBENCH_PLUGIN_ESR_PARSE_HPP
#define RFBENCH_PLUGIN_ESR_PARSE_HPP

#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

// The replies of the receiver taken apart; for the plugin, its tests and fuzzers.

namespace rfbench::plugins::esr {

/** What `*IDN?` says of a receiver this plugin drives. */
struct EsrIdentity {
  std::string model; // ESR7, ESRP3, ...
  std::string serial;
  std::string firmware;
  double max_frequency_hz = 0;
};

/**
 * Takes an `*IDN?` reply apart.
 *
 * @param reply `Rohde&Schwarz,<model>,<serial>,<firmware>`
 *
 * @return the identity, or Code::unsupported when it is no ESR3, ESR7, ESR26, ESRP3 or ESRP7
 */
[[nodiscard]] device::Result<EsrIdentity> parse_esr_identity(std::string_view reply);

/**
 * Reads a definite-length block of 32-bit numbers.
 *
 * @param block `#`, one digit d, d digits naming the bytes, the bytes as float32 little endian; a line end may follow
 *
 * @return the numbers, or Code::device_error
 */
[[nodiscard]] device::Result<std::vector<float>> parse_esr_block(std::string_view block);

/**
 * Reads a list of numbers.
 *
 * @param reply numbers separated by `,`; an empty reply is an empty list
 *
 * @return the numbers, or Code::device_error naming the one that is none
 */
[[nodiscard]] device::Result<std::vector<double>> parse_esr_list(std::string_view reply);

} // namespace rfbench::plugins::esr

#endif
