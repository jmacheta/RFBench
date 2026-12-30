#ifndef RFBENCH_TRANSPORT_BLOCK_HPP
#define RFBENCH_TRANSPORT_BLOCK_HPP

#include <bit>
#include <cstddef>
#include <cstring>
#include <expected>
#include <optional>
#include <string_view>
#include <vector>

// The IEEE 488.2 definite-length block, `#<n><n digits of length><data>`, of little-endian floats.

namespace rfbench::transport {

/** The bytes of a block's header and of its data. */
struct BlockSize {
  std::size_t header = 0;
  std::size_t data = 0;
};

/**
 * Reads the header at the start of a block.
 *
 * @param start the bytes read so far
 *
 * @return the sizes, nothing while the header is not whole, or why these bytes start no block
 */
[[nodiscard]] inline std::expected<std::optional<BlockSize>, std::string_view> block_size(std::string_view start) {
  auto const digit = [&start](std::size_t place) -> std::optional<std::size_t> {
    return start[place] >= '0' && start[place] <= '9' ? std::optional{static_cast<std::size_t>(start[place] - '0')} : std::nullopt;
  };
  if(start.size() < 2) {
    return std::nullopt;
  }
  auto const digits = digit(1);
  if(start[0] != '#' || !digits.has_value() || *digits == 0) {
    return std::unexpected{std::string_view{"the reply is no block of data"}};
  }
  if(start.size() < 2 + *digits) {
    return std::nullopt;
  }
  BlockSize size{.header = 2 + *digits, .data = 0};
  for(std::size_t place = 2; place < size.header; ++place) {
    auto const next = digit(place);
    if(!next.has_value()) {
      return std::unexpected{std::string_view{"the length of the block is no number"}};
    }
    size.data = (size.data * 10) + *next;
  }
  return size;
}

/** The whole floats of a block's data; a rest of fewer than four bytes is left out. */
[[nodiscard]] inline std::vector<float> floats_little_endian(std::string_view data) {
  static_assert(std::endian::native == std::endian::little, "the data is taken over as it is");
  std::vector<float> numbers(data.size() / sizeof(float));
  if(!numbers.empty()) {
    std::memcpy(numbers.data(), data.data(), numbers.size() * sizeof(float));
  }
  return numbers;
}

} // namespace rfbench::transport

#endif
