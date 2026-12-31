#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "rfbench/device/json.hpp"
#include "server_internal.hpp"

namespace rfbench::server {

nlohmann::json load_profiles(std::filesystem::path const &dir) {
  std::vector<std::filesystem::path> files;
  std::error_code ignored;
  if(!dir.empty()) {
    for(auto const &entry : std::filesystem::directory_iterator{dir, ignored}) {
      if(entry.path().extension() == ".json") {
        files.push_back(entry.path());
      }
    }
  }
  std::ranges::sort(files);
  std::vector<nlohmann::json> tests;
  for(auto const &file : files) {
    std::ifstream input{file};
    auto const read = device::parsed_json(std::string{std::istreambuf_iterator<char>{input}, {}});
    auto const text = [](nlohmann::json const &test, char const *key) { return test.contains(key) && test.at(key).is_string(); };
    if(!read.is_array() || !std::ranges::all_of(read, [&](auto const &test) { return text(test, "standard") && text(test, "version"); })) {
      logging::server_log(device::Level::warning, "not a list of profiles: " + file.filename().string());
      continue;
    }
    tests.insert(tests.end(), read.begin(), read.end());
  }
  // By standard, the newest version first; the tests of a file keep their order.
  std::ranges::stable_sort(tests, [](nlohmann::json const &one, nlohmann::json const &other) {
    if(one.at("standard") != other.at("standard")) {
      return one.at("standard") < other.at("standard");
    }
    return other.at("version") < one.at("version");
  });
  return tests;
}

} // namespace rfbench::server
