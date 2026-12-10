// Opens the vendor library and resolves its functions (doc/plugins/rsa.md §2a). Nothing here runs at module load or in discovery.

#include <cstdlib>
#include <tuple>

#include <dlfcn.h>

#include "rsa_device.hpp"

namespace rfbench::plugins::rsa {

std::vector<std::string> library_candidates() {
  return {"libRSA_API.so", "/usr/local/lib/libRSA_API.so"};
}

std::expected<Api, std::string> resolve_api(std::function<void *(char const *)> find_symbol) {
  Api api;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-macro-usage): symbols are void *; an X-macro over the list
#define X(name)                                                                                                                                      \
  api.name = reinterpret_cast<decltype(api.name)>(find_symbol(#name));                                                                               \
  if (api.name == nullptr) {                                                                                                                         \
    return std::unexpected{std::string{#name} + " not found"};                                                                                       \
  }
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  // NOLINTEND
  return api;
}

namespace {

// Opens one candidate with the libraries it needs; the handle is never closed.
std::expected<void *, std::string> open_candidate(std::string const &path) {
  // libusb reads LIBUSB_DEBUG when it initializes, so it is set before anything loads; a value the user set stays.
  setenv("LIBUSB_DEBUG", "0", 0); // NOLINT(concurrency-mt-unsafe): nothing else sets the environment
  // libstdc++ and libusb are needed by libcyusb_shared.so; a missing one shows when that library fails to load.
  std::ignore = dlopen("libstdc++.so.6", RTLD_NOW | RTLD_GLOBAL);
  std::ignore = dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
  std::string const cyusb = path.substr(0, path.rfind('/') + 1) + "libcyusb_shared.so";
  // NOLINTBEGIN(concurrency-mt-unsafe): the loader keeps the error text per thread
  if (dlopen(cyusb.c_str(), RTLD_NOW | RTLD_GLOBAL) == nullptr) {
    return std::unexpected{std::string{dlerror()}};
  }
  // The sanitizer runtimes abort a process that loads a library with RTLD_DEEPBIND.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
  constexpr int bind_flags = 0;
#else
  constexpr int bind_flags = RTLD_DEEPBIND;
#endif
  void *const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | bind_flags);
  if (handle == nullptr) {
    return std::unexpected{std::string{dlerror()}};
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return handle;
}

} // namespace

device::Result<Api> load_vendor_library(std::vector<std::string> const &candidates) {
  std::string errors;
  for (std::string const &candidate : candidates) {
    auto handle = open_candidate(candidate);
    if (handle) {
      auto api = resolve_api([&](char const *name) { return dlsym(*handle, name); }); // NOLINT(concurrency-mt-unsafe)
      if (api) {
        return *api;
      }
      handle = std::unexpected{api.error() + " in " + candidate};
    }
    errors += (errors.empty() ? "" : "; ") + handle.error();
  }
  return std::unexpected{device::Error{device::Code::unsupported,
                                       "cannot load the Tektronix RSA API (" + errors + "): install it from tek.com", {}}};
}

} // namespace rfbench::plugins::rsa
