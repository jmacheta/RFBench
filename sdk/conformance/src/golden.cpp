#include "rfbench/conformance/golden.hpp"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

namespace rfbench::conformance {

namespace {

// To twelve digits.
void round_numbers(nlohmann::json &json) { // NOLINT(misc-no-recursion): as deep as the value
  if(json.is_number_float()) {
    json = std::strtod(std::format("{:.12g}", json.get<double>()).c_str(), nullptr);
  } else if(json.is_structured()) {
    for(auto &item : json) {
      round_numbers(item);
    }
  }
}

} // namespace

void expect_golden(std::string const &file, nlohmann::json actual) {
  auto const path = std::filesystem::path{RFBENCH_GOLDEN_DIR} / file;
  round_numbers(actual);
  auto const *const update = std::getenv("RFBENCH_UPDATE_GOLDEN"); // NOLINT(concurrency-mt-unsafe): the tests set no environment
  if(update != nullptr && std::string_view{update} == "1") {
    std::ofstream out{path, std::ios::binary};
    out << actual.dump(2) << '\n';
    EXPECT_TRUE(out.good()) << "cannot write " << path;
    return;
  }
  std::ifstream stored{path, std::ios::binary};
  auto golden = nlohmann::json::parse(stored, nullptr, false);
  if(golden.is_discarded()) {
    ADD_FAILURE() << "no golden file " << path << "; write it with RFBENCH_UPDATE_GOLDEN=1";
    return;
  }
  round_numbers(golden);
  EXPECT_TRUE(golden == actual) << file << " differs; after a wanted change rewrite it with RFBENCH_UPDATE_GOLDEN=1 and run the web UI's tests.\n"
                                << nlohmann::json::diff(golden, actual).dump(1);
}

} // namespace rfbench::conformance
