#ifndef RFBENCH_TEST_SUPPORT_HW_TIERS_HPP
#define RFBENCH_TEST_SUPPORT_HW_TIERS_HPP

// The two tiers of the hardware tests (plan P5h2, doc/development/hardware_bench.md): a basic test (CTest label
// `hardware`) needs only the device attached and asserts nothing about what its RF input sees; an advanced test (label
// `hardware_rf`) measures over a known RF path and runs only when RFBENCH_RF_SETUP, a comma-separated list of setup
// names, names the one it needs. Every hardware test uses these functions for its skip checks.

#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rfbench::test_support {

// True when RFBENCH_HARDWARE=1; every hardware fixture skips with its message when this is false.
[[nodiscard]] inline bool hardware_requested() {
  char const *value = std::getenv("RFBENCH_HARDWARE"); // NOLINT(concurrency-mt-unsafe): the bench tests are single-threaded, so getenv never races
  return value != nullptr && std::string_view{value} == "1";
}

/**
 * The setup names RFBENCH_RF_SETUP lists, in order; empty when the variable is unset.
 *
 * @return the names, an empty entry counting as nothing
 */
[[nodiscard]] inline std::vector<std::string> rf_setups() {
  char const *value = std::getenv("RFBENCH_RF_SETUP"); // NOLINT(concurrency-mt-unsafe): the bench tests are single-threaded, so getenv never races
  std::vector<std::string> names;
  if (value == nullptr) {
    return names;
  }
  std::string_view const rest{value};
  for (std::size_t start = 0;;) {
    auto const comma = rest.find(',', start);
    auto const end = comma == std::string_view::npos ? rest.size() : comma;
    if (end > start) {
      names.emplace_back(rest.substr(start, end - start));
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return names;
}

// True when RFBENCH_RF_SETUP lists `name`; an advanced test skips with the name it needs when this is false.
[[nodiscard]] inline bool rf_setup(std::string_view name) {
  for (std::string const &listed : rf_setups()) {
    if (listed == name) {
      return true;
    }
  }
  return false;
}

/**
 * The number a listed setup name carries between `prefix` and `unit_suffix` — the RSA loopback is "rsa_loopback_" + dB
 * + "db".
 *
 * @param prefix the part every matching name starts with
 * @param unit_suffix the part every matching name ends with
 * @return the parsed number, or nothing when no listed name has that shape and parses fully as a number
 */
[[nodiscard]] inline std::optional<double> rf_setup_parameter(std::string_view prefix, std::string_view unit_suffix) {
  for (std::string const &listed : rf_setups()) {
    if (!listed.starts_with(prefix) || !listed.ends_with(unit_suffix) || listed.size() < prefix.size() + unit_suffix.size()) {
      continue;
    }
    std::string_view const number = listed.substr(prefix.size(), listed.size() - prefix.size() - unit_suffix.size());
    if (number.empty()) {
      continue;
    }
    double value = 0;
    auto const [last, error] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (error == std::errc{} && last == number.data() + number.size()) {
      return value;
    }
  }
  return std::nullopt;
}

} // namespace rfbench::test_support

#endif