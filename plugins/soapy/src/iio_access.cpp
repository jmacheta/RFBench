// The libiio attribute access of the soapy plugin (doc/plugins/soapy.md §6f): the plugin's own libiio context for a
// plutosdr device over the Ethernet transport, reached over dlopen/dlsym because the build machine carries no libiio
// development package — only the runtime library the SoapyPlutoSDR module already loads. The prototypes below are the
// libiio 0.26 public API (iio.h); a symbol that is missing makes the attributes unavailable, never the open fail.

#include "iio_access.hpp"

#include <dlfcn.h>

#include <array>
#include <sys/types.h>

namespace rfbench::plugins::soapy {

namespace {

// The libiio 0.26 public API the wrapper uses (iio.h). The structs are opaque here; the functions are resolved with
// dlsym and called through the pointers the Impl holds.
extern "C" {
using CreateContextFn = struct iio_context *(*)(const char *uri);
using DestroyContextFn = void (*)(struct iio_context *context);
using FindDeviceFn = struct iio_device *(*)(const struct iio_context *context, const char *name);
using FindChannelFn = struct iio_channel *(*)(const struct iio_device *device, const char *name, bool output);
using DeviceAttrReadFn = ssize_t (*)(const struct iio_device *device, const char *attr, char *dst, size_t len);
using DeviceAttrWriteFn = ssize_t (*)(const struct iio_device *device, const char *attr, const char *src);
using ChannelAttrReadFn = ssize_t (*)(const struct iio_channel *channel, const char *attr, char *dst, size_t len);
using ChannelAttrWriteFn = ssize_t (*)(const struct iio_channel *channel, const char *attr, const char *src);
} // extern "C"

// Resolves one symbol, or answers nullptr when the library or the symbol is missing.
void *symbol(void *library, char const *name) {
  return library == nullptr ? nullptr : dlsym(library, name);
}

// Resolves one libiio function into `slot` and says whether it was found (the same interop the rsa plugin's dlsym uses).
template <class Pointer>
bool resolve(Pointer &slot, void *library, char const *name) { // NOLINT(readability-convert-member-functions-to-static): the anonymous namespace makes it static already
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a function pointer only ever comes from dlsym as void *
  slot = reinterpret_cast<Pointer>(symbol(library, name));
  return slot != nullptr;
}

} // namespace

// The context and the resolved functions; owned by the IioAccess.
struct IioAccess::Impl {
  void *library = nullptr; // the dlopen handle of libiio.so.0
  struct iio_context *context = nullptr;
  DestroyContextFn destroy_context = nullptr;
  FindDeviceFn find_device = nullptr;
  FindChannelFn find_channel = nullptr;
  DeviceAttrReadFn device_attr_read = nullptr;
  DeviceAttrWriteFn device_attr_write = nullptr;
  ChannelAttrReadFn channel_attr_read = nullptr;
  ChannelAttrWriteFn channel_attr_write = nullptr;

  ~Impl() {
    if (context != nullptr && destroy_context != nullptr) {
      destroy_context(context);
    }
    if (library != nullptr) {
      dlclose(library);
    }
  }
  Impl() = default;
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;

  // The channel `channel` (input) of the device `device_name`, or nullptr when either is absent. The libiio functions
  // take and answer const pointers (§6f), so the wrapper holds them as const throughout.
  [[nodiscard]] const struct iio_channel *channel(std::string const &device_name, std::string const &channel) const {
    const struct iio_device *const device = find_device == nullptr ? nullptr : find_device(context, device_name.c_str());
    if (device == nullptr || find_channel == nullptr) {
      return nullptr;
    }
    return find_channel(device, channel.c_str(), false);
  }
  [[nodiscard]] const struct iio_device *device(std::string const &device_name) const {
    return find_device == nullptr ? nullptr : find_device(context, device_name.c_str());
  }
};

std::optional<IioAccess> IioAccess::open(std::string const &uri) {
  // The module already loaded libiio.so.0 as a dependency, so this dlopen resolves the same library; the exact
  // versioned soname is the file the runtime carries (§6f).
  void *library = dlopen("libiio.so.0", RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) {
    return std::nullopt;
  }
  auto impl = std::make_unique<Impl>();
  impl->library = library;
  CreateContextFn create = nullptr;
  bool const have_all =
      resolve(impl->destroy_context, library, "iio_context_destroy") && resolve(impl->find_device, library, "iio_context_find_device") &&
      resolve(impl->find_channel, library, "iio_device_find_channel") &&
      resolve(impl->device_attr_read, library, "iio_device_attr_read") && resolve(impl->device_attr_write, library, "iio_device_attr_write") &&
      resolve(impl->channel_attr_read, library, "iio_channel_attr_read") && resolve(impl->channel_attr_write, library, "iio_channel_attr_write") &&
      resolve(create, library, "iio_create_context_from_uri");
  if (!have_all) {
    return std::nullopt; // a missing symbol makes the attributes unavailable, not the open fail
  }
  impl->context = create(uri.c_str());
  if (impl->context == nullptr) {
    return std::nullopt;
  }
  IioAccess access;
  access.impl = std::move(impl);
  return access;
}

// The out-of-line definitions sit here, where Impl is complete, so the unique_ptr members move and delete it (iio_access.hpp).
IioAccess::~IioAccess() = default;
IioAccess::IioAccess(IioAccess &&) = default;
IioAccess &IioAccess::operator=(IioAccess &&) = default;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers (§6f)
std::optional<std::string> IioAccess::device_attr_read(std::string const &device_name, std::string const &attr) const {
  if (!impl || impl->context == nullptr) {
    return std::nullopt;
  }
  const struct iio_device *const device = impl->device(device_name);
  if (device == nullptr) {
    return std::nullopt;
  }
  std::array<char, 64> buffer{};
  ssize_t const read = impl->device_attr_read(device, attr.c_str(), buffer.data(), buffer.size() - 1);
  if (read < 0) {
    return std::nullopt; // absent or unreadable
  }
  buffer[static_cast<std::size_t>(read)] = '\0';
  return std::string(buffer.data());
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers (§6f)
std::optional<std::string> IioAccess::channel_attr_read(std::string const &device_name, std::string const &channel,
                                                        std::string const &attr) const {
  if (!impl || impl->context == nullptr) {
    return std::nullopt;
  }
  const struct iio_channel *const chn = impl->channel(device_name, channel);
  if (chn == nullptr) {
    return std::nullopt;
  }
  std::array<char, 64> buffer{};
  ssize_t const read = impl->channel_attr_read(chn, attr.c_str(), buffer.data(), buffer.size() - 1);
  if (read < 0) {
    return std::nullopt;
  }
  buffer[static_cast<std::size_t>(read)] = '\0';
  return std::string(buffer.data());
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device and attribute names are distinct libiio identifiers (§6f)
bool IioAccess::device_attr_write(std::string const &device_name, std::string const &attr,
                                  std::string const &value) const {
  if (!impl || impl->context == nullptr) {
    return false;
  }
  const struct iio_device *const device = impl->device(device_name);
  if (device == nullptr) {
    return false;
  }
  return impl->device_attr_write(device, attr.c_str(), value.c_str()) >= 0;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the device, channel and attribute names are distinct libiio identifiers (§6f)
bool IioAccess::channel_attr_write(std::string const &device_name, std::string const &channel,
                                   std::string const &attr, std::string const &value) const {
  if (!impl || impl->context == nullptr) {
    return false;
  }
  const struct iio_channel *const chn = impl->channel(device_name, channel);
  if (chn == nullptr) {
    return false;
  }
  return impl->channel_attr_write(chn, attr.c_str(), value.c_str()) >= 0;
}

} // namespace rfbench::plugins::soapy