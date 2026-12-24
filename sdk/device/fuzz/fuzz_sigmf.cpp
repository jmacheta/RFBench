// Fuzz target: parse_sigmf_meta on arbitrary text; an accepted file has a supported datatype and ordered captures with a
// positive rate, the first at sample 0.
#include "rfbench/device/sigmf.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  auto const parsed = rfbench::device::parse_sigmf_meta(text);
  if(!parsed.has_value()) {
    return 0;
  }
  if(rfbench::device::sigmf_sample_bytes(parsed->datatype) == 0 || parsed->captures.empty() || parsed->captures.front().sample_start != 0 ||
     parsed->channels < 1 || parsed->channels > rfbench::device::sigmf_max_channels || parsed->labels.size() != parsed->channels) {
    std::abort();
  }
  std::uint64_t last = 0;
  for(auto const &capture : parsed->captures) {
    if(capture.sample_start < last || !(capture.rate > 0)) {
      std::abort();
    }
    last = capture.sample_start;
  }
  return 0;
}
