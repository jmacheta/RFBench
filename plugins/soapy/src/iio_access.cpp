// Loaded at run time, because only libiio's runtime library is needed: the SoapyPlutoSDR module already loads it.

#include "iio_access.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/types.h>
#endif

namespace rfbench::plugins::soapy {

namespace {

#ifdef _WIN32
using ssize_t = SSIZE_T;
void *open_libiio() { return LoadLibraryW(L"libiio.dll"); }
void close_library(void *library) { FreeLibrary(static_cast<HMODULE>(library)); }
void *symbol(void *library, char const *name) { return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(library), name)); }
#else
void *open_libiio() { return dlopen("libiio.so.0", RTLD_NOW | RTLD_LOCAL); }
void close_library(void *library) { dlclose(library); }
void *symbol(void *library, char const *name) { return dlsym(library, name); }
#endif

// libiio 0.26 (iio.h)
extern "C" {
using CreateContextFn = struct iio_context *(*)(char const *uri);
using DestroyContextFn = void (*)(struct iio_context *context);
using FindDeviceFn = struct iio_device *(*)(const struct iio_context *context, char const *name);
using FindChannelFn = struct iio_channel *(*)(const struct iio_device *device, char const *name, bool output);
using DeviceAttrReadFn = ssize_t (*)(const struct iio_device *device, char const *attr, char *dst, size_t len);
using DeviceAttrWriteFn = ssize_t (*)(const struct iio_device *device, char const *attr, char const *src);
using ChannelAttrReadFn = ssize_t (*)(const struct iio_channel *channel, char const *attr, char *dst, size_t len);
using ChannelAttrWriteFn = ssize_t (*)(const struct iio_channel *channel, char const *attr, char const *src);
using ChannelEnableFn = void (*)(struct iio_channel *channel);
using CreateBufferFn = struct iio_buffer *(*)(const struct iio_device *device, size_t samples, bool cyclic);
using BufferFn = void (*)(struct iio_buffer *buffer);
using BufferMoveFn = ssize_t (*)(struct iio_buffer *buffer);
using BufferStartFn = void *(*)(const struct iio_buffer *buffer);
using SetTimeoutFn = int (*)(struct iio_context *context, unsigned int timeout_ms);
} // extern "C"

struct StreamCalls {
  ChannelEnableFn enable = nullptr;
  ChannelEnableFn disable = nullptr;
  CreateBufferFn create = nullptr;
  BufferFn destroy = nullptr;
  BufferMoveFn refill = nullptr;
  BufferMoveFn push = nullptr;
  BufferStartFn start = nullptr;
};

constexpr float full_scale = 2048.0F;      // 12 bits, sign extended for the receivers
constexpr float transmit_scale = 32752.0F; // 12 bits in the upper ones of 16
constexpr unsigned int io_timeout_ms = 2000;
constexpr std::size_t converters = 4; // I and Q of two channels

template <class Pointer>
// NOLINTNEXTLINE(readability-convert-member-functions-to-static): the anonymous namespace makes it static already
bool resolve(Pointer &slot, void *library, char const *name) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a function pointer only ever comes from dlsym as void *
  slot = reinterpret_cast<Pointer>(symbol(library, name));
  return slot != nullptr;
}

} // namespace

struct IioAccess::Impl {
  void *library = nullptr;
  struct iio_context *context = nullptr;
  DestroyContextFn destroy_context = nullptr;
  FindDeviceFn find_device = nullptr;
  FindChannelFn find_channel = nullptr;
  DeviceAttrReadFn device_attr_read = nullptr;
  DeviceAttrWriteFn device_attr_write = nullptr;
  ChannelAttrReadFn channel_attr_read = nullptr;
  ChannelAttrWriteFn channel_attr_write = nullptr;
  StreamCalls stream;
  bool streams = false; // every StreamCalls entry is there

  ~Impl() {
    if(context != nullptr && destroy_context != nullptr) {
      destroy_context(context);
    }
    if(library != nullptr) {
      close_library(library);
    }
  }
  Impl() = default;
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;

  // nullptr when the device or the channel is absent.
  [[nodiscard]] struct iio_channel *channel(std::string const &device_name, std::string const &channel, bool output) const {
    const struct iio_device *const device = find_device == nullptr ? nullptr : find_device(context, device_name.c_str());
    if(device == nullptr || find_channel == nullptr) {
      return nullptr;
    }
    return find_channel(device, channel.c_str(), output);
  }
  [[nodiscard]] const struct iio_device *device(std::string const &device_name) const {
    return find_device == nullptr ? nullptr : find_device(context, device_name.c_str());
  }
};

std::optional<IioAccess> IioAccess::open(std::string const &uri) {
  // The library the SoapyPlutoSDR module already loaded.
  void *library = open_libiio();
  if(library == nullptr) {
    return std::nullopt;
  }
  auto impl = std::make_unique<Impl>();
  impl->library = library;
  CreateContextFn create = nullptr;
  bool const have_all =
      resolve(impl->destroy_context, library, "iio_context_destroy") && resolve(impl->find_device, library, "iio_context_find_device") &&
      resolve(impl->find_channel, library, "iio_device_find_channel") && resolve(impl->device_attr_read, library, "iio_device_attr_read") &&
      resolve(impl->device_attr_write, library, "iio_device_attr_write") && resolve(impl->channel_attr_read, library, "iio_channel_attr_read") &&
      resolve(impl->channel_attr_write, library, "iio_channel_attr_write") && resolve(create, library, "iio_create_context_from_uri");
  if(!have_all) {
    return std::nullopt; // a missing symbol makes the attributes unavailable, not the open fail
  }
  StreamCalls &stream = impl->stream;
  SetTimeoutFn set_timeout = nullptr;
  impl->streams = resolve(stream.enable, library, "iio_channel_enable") && resolve(stream.disable, library, "iio_channel_disable") &&
                  resolve(stream.create, library, "iio_device_create_buffer") && resolve(stream.destroy, library, "iio_buffer_destroy") &&
                  resolve(stream.refill, library, "iio_buffer_refill") && resolve(stream.push, library, "iio_buffer_push") &&
                  resolve(stream.start, library, "iio_buffer_start") && resolve(set_timeout, library, "iio_context_set_timeout");
  impl->context = create(uri.c_str());
  if(impl->context == nullptr) {
    return std::nullopt;
  }
  if(impl->streams) {
    set_timeout(impl->context, io_timeout_ms);
  }
  IioAccess access;
  access.impl = std::move(impl);
  return access;
}

namespace {

// Nothing when the attribute is absent or unreadable.
std::optional<std::string> attribute_text(auto const &read) {
  std::array<char, 64> buffer{};
  auto const length = read(buffer.data(), buffer.size() - 1);
  if(length < 0) {
    return std::nullopt;
  }
  buffer[static_cast<std::size_t>(length)] = '\0';
  return std::string(buffer.data());
}

} // namespace

// Here Impl is complete, as its unique_ptr needs.
IioAccess::~IioAccess() = default;
IioAccess::IioAccess(IioAccess &&) = default;
IioAccess &IioAccess::operator=(IioAccess &&) = default;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers
std::optional<std::string> IioAccess::device_attr_read(std::string const &device_name, std::string const &attr) const {
  RFBENCH_ASSERT(impl != nullptr); // not moved from
  const struct iio_device *const device = impl->device(device_name);
  if(device == nullptr) {
    return std::nullopt;
  }
  return attribute_text([&](char *data, std::size_t size) { return impl->device_attr_read(device, attr.c_str(), data, size); });
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers
std::optional<std::string> IioAccess::channel_attr_read(std::string const &device_name, std::string const &channel, std::string const &attr,
                                                        bool output) const {
  RFBENCH_ASSERT(impl != nullptr); // not moved from
  const struct iio_channel *const chn = impl->channel(device_name, channel, output);
  if(chn == nullptr) {
    return std::nullopt;
  }
  return attribute_text([&](char *data, std::size_t size) { return impl->channel_attr_read(chn, attr.c_str(), data, size); });
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers
bool IioAccess::device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) const {
  RFBENCH_ASSERT(impl != nullptr); // not moved from
  const struct iio_device *const device = impl->device(device_name);
  if(device == nullptr) {
    return false;
  }
  return impl->device_attr_write(device, attr.c_str(), value.c_str()) >= 0;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers
bool IioAccess::channel_attr_write(std::string const &device_name, std::string const &channel, std::string const &attr, std::string const &value,
                                   bool output) const {
  RFBENCH_ASSERT(impl != nullptr); // not moved from
  const struct iio_channel *const chn = impl->channel(device_name, channel, output);
  if(chn == nullptr) {
    return false;
  }
  return impl->channel_attr_write(chn, attr.c_str(), value.c_str()) >= 0;
}

bool IioAccess::has_channel(std::string const &device_name, std::string const &channel, bool output) const {
  return impl && impl->context != nullptr && impl->channel(device_name, channel, output) != nullptr;
}

struct IioStream::Impl {
  StreamCalls calls;
  const struct iio_device *device = nullptr;
  std::array<struct iio_channel *, converters> all{};
  std::array<bool, converters> used{};
  std::size_t channels = 0;
  struct iio_buffer *buffer = nullptr;
  std::size_t length = 0;   // of one buffer, in samples
  std::size_t position = 0; // the samples of the buffer already moved

  // One sample of every channel: I and Q each.
  [[nodiscard]] std::size_t stride() const { return 2 * channels; }
  [[nodiscard]] std::int16_t *samples() const { return static_cast<std::int16_t *>(calls.start(buffer)); }
};

std::unique_ptr<IioStream> IioAccess::stream(bool output, std::vector<std::size_t> const &numbers) const {
  std::string const name = output ? "cf-ad9361-dds-core-lpc" : "cf-ad9361-lpc";
  if(!impl || !impl->streams) {
    return nullptr;
  }
  auto made = std::make_unique<IioStream::Impl>();
  made->calls = impl->stream;
  made->device = impl->device(name);
  made->channels = numbers.size();
  for(std::size_t index = 0; index < converters; ++index) {
    made->all.at(index) = impl->channel(name, "voltage" + std::to_string(index), output);
    made->used.at(index) = std::ranges::contains(numbers, index / 2);
    if(made->all.at(index) == nullptr) {
      return nullptr;
    }
  }
  return std::make_unique<IioStream>(std::move(made));
}

IioStream::IioStream(std::unique_ptr<Impl> impl) : impl(std::move(impl)) {}
IioStream::~IioStream() { stop(); }

bool IioStream::running() const { return impl->buffer != nullptr; }

void IioStream::stop() {
  if(impl->buffer != nullptr) {
    impl->calls.destroy(impl->buffer);
    impl->buffer = nullptr;
  }
}

bool IioStream::start(std::size_t samples) {
  stop();
  for(std::size_t index = 0; index < converters; ++index) {
    (impl->used.at(index) ? impl->calls.enable : impl->calls.disable)(impl->all.at(index));
  }
  impl->buffer = impl->calls.create(impl->device, samples, false);
  impl->length = samples;
  impl->position = 0;
  return impl->buffer != nullptr;
}

long IioStream::read(void *const *channels, std::size_t samples, bool cs16) {
  if(impl->buffer == nullptr) {
    return -EPIPE;
  }
  if(impl->position == 0) {
    if(ssize_t const got = impl->calls.refill(impl->buffer); got < 0) {
      return static_cast<long>(got);
    }
  }
  std::size_t const count = std::min(samples, impl->length - impl->position);
  std::size_t const stride = impl->stride();
  std::int16_t const *const from = impl->samples() + (impl->position * stride);
  for(std::size_t channel = 0; channel < impl->channels; ++channel) {
    for(std::size_t index = 0; index < count; ++index) {
      std::int16_t const *const pair = from + (index * stride) + (2 * channel);
      if(cs16) {
        std::memcpy(static_cast<std::int16_t *>(channels[channel]) + (2 * index), pair, 2 * sizeof(std::int16_t));
      } else {
        static_cast<std::complex<float> *>(channels[channel])[index] = {static_cast<float>(pair[0]) / full_scale,
                                                                        static_cast<float>(pair[1]) / full_scale};
      }
    }
  }
  impl->position = (impl->position + count) % impl->length;
  return static_cast<long>(count);
}

long IioStream::write(void const *const *channels, std::size_t samples) {
  if(impl->buffer == nullptr) {
    return -EPIPE;
  }
  std::size_t const count = std::min(samples, impl->length - impl->position);
  std::size_t const stride = impl->stride();
  std::int16_t *const into = impl->samples() + (impl->position * stride);
  auto const scaled = [](float value) { return static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0F, 1.0F) * transmit_scale)); };
  for(std::size_t channel = 0; channel < impl->channels; ++channel) {
    for(std::size_t index = 0; index < count; ++index) {
      std::complex<float> const sample = static_cast<std::complex<float> const *>(channels[channel])[index];
      std::int16_t *const pair = into + (index * stride) + (2 * channel);
      pair[0] = scaled(sample.real());
      pair[1] = scaled(sample.imag());
    }
  }
  impl->position = (impl->position + count) % impl->length;
  if(impl->position == 0) { // full
    if(ssize_t const sent = impl->calls.push(impl->buffer); sent < 0) {
      return static_cast<long>(sent);
    }
  }
  return static_cast<long>(count);
}

} // namespace rfbench::plugins::soapy
