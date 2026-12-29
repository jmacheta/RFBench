// Runs the fuzz targets' corpora without libFuzzer. A last call without data (nullptr, 0) lets a target that keeps threads
// between inputs stop them.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

#include "../include/rfbench/test_support/fuzz_reach.hpp"

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size);

int main(int argc, char **argv) {
  constexpr int patience = 5;
  rfbench::test_support::fuzz_reach.patience = patience;
  std::size_t replayed = 0;
  for(int i = 1; i < argc; ++i) {
    std::filesystem::path const directory(argv[i]);
    if(!std::filesystem::is_directory(directory)) {
      continue;
    }
    for(auto const &entry : std::filesystem::directory_iterator(directory)) {
      if(!entry.is_regular_file()) {
        continue;
      }
      std::ifstream file(entry.path(), std::ios::binary);
      std::vector<std::uint8_t> const bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      std::uint8_t const none = 0;
      LLVMFuzzerTestOneInput(bytes.empty() ? &none : bytes.data(), bytes.size());
      ++replayed;
    }
  }
  LLVMFuzzerTestOneInput(nullptr, 0);
  std::cout << replayed << " inputs replayed\n";
  if(auto const &reach = rfbench::test_support::fuzz_reach; reach.runs > 0 && reach.frames == 0) {
    std::cout << "none of them brings the device to a frame\n";
    return 1;
  }
  return 0;
}
