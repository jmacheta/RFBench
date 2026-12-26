// Loaded at run time, because only libiio's runtime library is needed: the SoapyPlutoSDR module already loads it.

#include "iio_access.hpp"

#include <array>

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
} // extern "C"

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

  // Input channels only; nullptr when the device or the channel is absent.
  [[nodiscard]] const struct iio_channel *channel(std::string const &device_name, std::string const &channel) const {
    const struct iio_device *const device = find_device == nullptr ? nullptr : find_device(context, device_name.c_str());
    if(device == nullptr || find_channel == nullptr) {
      return nullptr;
    }
    return find_channel(device, channel.c_str(), false);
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
  impl->context = create(uri.c_str());
  if(impl->context == nullptr) {
    return std::nullopt;
  }
  IioAccess access;
  access.impl = std::move(impl);
  return access;
}

// Here Impl is complete, as its unique_ptr needs.
IioAccess::~IioAccess() = default;
IioAccess::IioAccess(IioAccess &&) = default;
IioAccess &IioAccess::operator=(IioAccess &&) = default;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers
std::optional<std::string> IioAccess::device_attr_read(std::string const &device_name, std::string const &attr) const {
  if(!impl || impl->context == nullptr) {
    return std::nullopt;
  }
  const struct iio_device *const device = impl->device(device_name);
  if(device == nullptr) {
    return std::nullopt;
  }
  std::array<char, 64> buffer{};
  ssize_t const read = impl->device_attr_read(device, attr.c_str(), buffer.data(), buffer.size() - 1);
  if(read < 0) {
    return std::nullopt; // absent or unreadable
  }
  buffer[static_cast<std::size_t>(read)] = '\0';
  return std::string(buffer.data());
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers
std::optional<std::string> IioAccess::channel_attr_read(std::string const &device_name, std::string const &channel, std::string const &attr) const {
  if(!impl || impl->context == nullptr) {
    return std::nullopt;
  }
  const struct iio_channel *const chn = impl->channel(device_name, channel);
  if(chn == nullptr) {
    return std::nullopt;
  }
  std::array<char, 64> buffer{};
  ssize_t const read = impl->channel_attr_read(chn, attr.c_str(), buffer.data(), buffer.size() - 1);
  if(read < 0) {
    return std::nullopt;
  }
  buffer[static_cast<std::size_t>(read)] = '\0';
  return std::string(buffer.data());
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers
bool IioAccess::device_attr_write(std::string const &device_name, std::string const &attr, std::string const &value) const {
  if(!impl || impl->context == nullptr) {
    return false;
  }
  const struct iio_device *const device = impl->device(device_name);
  if(device == nullptr) {
    return false;
  }
  return impl->device_attr_write(device, attr.c_str(), value.c_str()) >= 0;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers
bool IioAccess::channel_attr_write(std::string const &device_name, std::string const &channel, std::string const &attr,
                                   std::string const &value) const {
  if(!impl || impl->context == nullptr) {
    return false;
  }
  const struct iio_channel *const chn = impl->channel(device_name, channel);
  if(chn == nullptr) {
    return false;
  }
  return impl->channel_attr_write(chn, attr.c_str(), value.c_str()) >= 0;
}

} // namespace rfbench::plugins::soapy
