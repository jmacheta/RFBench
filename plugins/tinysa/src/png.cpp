// The screen capture's file: an 8-bit RGB PNG whose zlib stream holds stored blocks, so no compression library is needed.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace rfbench::plugins::tinysa {

namespace {

constexpr std::size_t stored_block_max = 0xFFFF;
constexpr std::uint32_t crc_start = 0xFFFFFFFFU;
constexpr std::uint32_t crc_polynomial = 0xEDB88320U; // bit-reversed, as PNG and zlib use it
constexpr std::string_view signature{"\x89PNG\r\n\x1a\n", 8};
constexpr std::string_view rgb_format{"\x08\x02\x00\x00\x00", 5}; // 8 bits, RGB, deflate, adaptive filtering, no interlace

void append_be32(std::string &out, std::uint32_t value) {
  for(unsigned const shift : {24U, 16U, 8U, 0U}) {
    out.push_back(static_cast<char>((value >> shift) & 0xFFU));
  }
}

std::uint32_t crc32(std::string_view data) {
  std::uint32_t crc = crc_start;
  for(char const byte : data) {
    crc ^= static_cast<unsigned char>(byte);
    for(int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? crc_polynomial : 0U);
    }
  }
  return ~crc;
}

std::uint32_t adler32(std::string_view data) {
  constexpr std::uint32_t modulus = 65521;
  std::uint32_t low = 1;
  std::uint32_t high = 0;
  for(char const byte : data) {
    low = (low + static_cast<unsigned char>(byte)) % modulus;
    high = (high + low) % modulus;
  }
  return (high << 16U) | low;
}

// One chunk: the data's length, the type and data, their CRC.
void append_chunk(std::string &out, std::string_view type, std::string_view data) {
  append_be32(out, static_cast<std::uint32_t>(data.size()));
  std::size_t const start = out.size();
  out += type;
  out += data;
  append_be32(out, crc32(std::string_view{out}.substr(start)));
}

// ponytail: stored blocks, a 480x320 screen is 460 kB; compress when that is too much for a download.
std::string zlib_stored(std::string_view data) {
  std::string out{"\x78\x01", 2};
  for(std::size_t at = 0; at < data.size();) {
    std::size_t const size = std::min(stored_block_max, data.size() - at);
    out.push_back(at + size == data.size() ? '\x01' : '\x00');
    out.push_back(static_cast<char>(size & 0xFFU));
    out.push_back(static_cast<char>(size >> 8U));
    out.push_back(static_cast<char>(~size & 0xFFU));
    out.push_back(static_cast<char>((~size >> 8U) & 0xFFU));
    out += data.substr(at, size);
    at += size;
  }
  append_be32(out, adler32(data));
  return out;
}

} // namespace

device::Bytes png_of_rgb565(std::string_view pixels, std::uint32_t width, std::uint32_t height) {
  std::string rows;
  rows.reserve(std::size_t{height} * (1 + std::size_t{width} * 3));
  std::size_t next = 0;
  for(std::uint32_t y = 0; y < height; ++y) {
    rows.push_back('\0'); // the row's filter: none
    for(std::uint32_t x = 0; x < width; ++x, next += 2) {
      unsigned const pixel = (static_cast<unsigned>(static_cast<unsigned char>(pixels[next])) << 8U) | static_cast<unsigned char>(pixels[next + 1]);
      // Five or six bits widened to eight by repeating the top ones, so that full scale stays full scale.
      unsigned const red = pixel >> 11U;
      unsigned const green = (pixel >> 5U) & 0x3FU;
      unsigned const blue = pixel & 0x1FU;
      rows.push_back(static_cast<char>((red << 3U) | (red >> 2U)));
      rows.push_back(static_cast<char>((green << 2U) | (green >> 4U)));
      rows.push_back(static_cast<char>((blue << 3U) | (blue >> 2U)));
    }
  }
  std::string header;
  append_be32(header, width);
  append_be32(header, height);
  header += rgb_format;

  std::string file{signature};
  append_chunk(file, "IHDR", header);
  append_chunk(file, "IDAT", zlib_stored(rows));
  append_chunk(file, "IEND", "");
  auto const bytes = std::as_bytes(std::span{file});
  return device::Bytes{bytes.begin(), bytes.end()};
}

} // namespace rfbench::plugins::tinysa
