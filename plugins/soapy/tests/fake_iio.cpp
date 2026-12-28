// Stands in for libiio 0.26: dlopen finds a library that is loaded already by its soname.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include <sys/types.h>

// NOLINTBEGIN(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables): the names and the state of a C library
struct iio_context {};
struct iio_device {
  bool output;
};
struct iio_channel {
  bool enabled;
};
struct iio_buffer {
  mutable std::vector<std::int16_t> samples;
};

namespace {

constexpr std::size_t converters = 4;

iio_context context;
iio_device receiver{.output = false};
iio_device transmitter{.output = true};
std::array<std::array<iio_channel, converters>, 2> channels; // receivers, transmitters
iio_buffer *open_buffer = nullptr;
std::vector<std::int16_t> pushed;
std::int16_t next_sample = 0;

std::size_t enabled_of(bool output) {
  std::size_t count = 0;
  for(auto const &channel : channels.at(output ? 1 : 0)) {
    count += channel.enabled ? 1 : 0;
  }
  return count;
}

} // namespace

extern "C" {

iio_context *iio_create_context_from_uri(char const *uri) { return std::string_view{uri} == "ip:fake" ? &context : nullptr; }
void iio_context_destroy(iio_context * /*context*/) {}
int iio_context_set_timeout(iio_context * /*context*/, unsigned int /*timeout_ms*/) { return 0; }
iio_device *iio_context_find_device(iio_context const * /*context*/, char const *name) {
  std::string_view const wanted{name};
  if(wanted == "cf-ad9361-lpc") {
    return &receiver;
  }
  return wanted == "cf-ad9361-dds-core-lpc" ? &transmitter : nullptr;
}
iio_channel *iio_device_find_channel(iio_device const *device, char const *name, bool output) {
  std::string_view const wanted{name};
  auto const number = static_cast<std::size_t>(wanted.back() - '0');
  return device->output == output && wanted.starts_with("voltage") && number < converters ? &channels.at(output ? 1 : 0).at(number) : nullptr;
}
ssize_t iio_device_attr_read(iio_device const * /*device*/, char const * /*attr*/, char * /*dst*/, size_t /*len*/) { return -1; }
ssize_t iio_device_attr_write(iio_device const * /*device*/, char const * /*attr*/, char const * /*src*/) { return -1; }
ssize_t iio_channel_attr_read(iio_channel const * /*channel*/, char const * /*attr*/, char * /*dst*/, size_t /*len*/) { return -1; }
ssize_t iio_channel_attr_write(iio_channel const * /*channel*/, char const * /*attr*/, char const * /*src*/) { return -1; }
void iio_channel_enable(iio_channel *channel) { channel->enabled = true; }
void iio_channel_disable(iio_channel *channel) { channel->enabled = false; }

iio_buffer *iio_device_create_buffer(iio_device const *device, size_t samples, bool /*cyclic*/) {
  open_buffer = new iio_buffer{.samples = std::vector<std::int16_t>(samples * enabled_of(device->output))};
  return open_buffer;
}
void iio_buffer_destroy(iio_buffer *buffer) {
  delete buffer;
  open_buffer = nullptr;
}
/** Counts on from buffer to buffer. */
ssize_t iio_buffer_refill(iio_buffer *buffer) {
  for(auto &sample : buffer->samples) {
    sample = next_sample++;
  }
  return static_cast<ssize_t>(buffer->samples.size() * sizeof(std::int16_t));
}
ssize_t iio_buffer_push(iio_buffer *buffer) {
  pushed = buffer->samples;
  return static_cast<ssize_t>(buffer->samples.size() * sizeof(std::int16_t));
}
void *iio_buffer_start(iio_buffer const *buffer) { return buffer->samples.data(); }

// for the test
std::vector<std::int16_t> const *fake_iio_pushed() { return &pushed; }
bool fake_iio_open() { return open_buffer != nullptr; }
}
// NOLINTEND(readability-identifier-naming,cppcoreguidelines-avoid-non-const-global-variables)
