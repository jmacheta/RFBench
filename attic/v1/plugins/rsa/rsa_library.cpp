// Opens the vendor library and resolves its functions. The library is opened by the first call of api(), in discovery or in open.
#include <array>
#include <cstdlib>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <dlfcn.h>

#include "rsa_api.hpp"

namespace rfbench::rsa {

namespace {

// The versions the library is known to deliver wrong data in.
constexpr std::string_view version_with_doubled_blocks = "2.0.0096";
constexpr std::size_t version_length = 200; // the header gives no length; versions are about 10 characters

/**
 * Lists where the vendor library is looked for.
 *
 * @return RFBENCH_RSA_API_LIBRARY when it is set, else the system's library search and the vendor's install folder
 */
[[nodiscard]] std::vector<std::string> library_candidates() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing in the process sets the environment
  if(char const *const from_env = std::getenv("RFBENCH_RSA_API_LIBRARY"); from_env != nullptr && *from_env != '\0') {
    return {from_env};
  }
  return {"libRSA_API.so", "/usr/local/lib/libRSA_API.so"};
}

/**
 * Opens one candidate of the vendor library, with the libraries it needs.
 *
 * @param path the library file
 *
 * @return the handle, never closed, or the loader's message
 */
[[nodiscard]] std::expected<void *, std::string> open_library(std::string const &path) {
  // The vendor library closes its USB handle with transfers in flight and libusb prints a line for each at every disconnect; libusb reads
  // LIBUSB_DEBUG when it initializes, so it is set before anything loads, and a value that the user set stays.
  setenv("LIBUSB_DEBUG", "0", 0); // NOLINT(concurrency-mt-unsafe): runs once, before the library starts its threads
  // libRSA_API.so exports about 900 boost symbols that clash with other libraries of the process: RTLD_DEEPBIND keeps its own. It leaves the
  // cyusb symbols undefined, so libcyusb_shared.so, which sits next to it and needs libusb, goes in first and global.
  std::string const cyusb = path.substr(0, path.rfind('/') + 1) + "libcyusb_shared.so";
  // the results are not needed: a library that is missing shows when the next one fails to load
  std::ignore = dlopen("libstdc++.so.6", RTLD_NOW | RTLD_GLOBAL); // cyusb needs its typeinfo, which a process that loads modules locally lacks
  std::ignore = dlopen("libusb-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
  // NOLINTBEGIN(concurrency-mt-unsafe): glibc and musl keep the dlerror message per thread
  if(dlopen(cyusb.c_str(), RTLD_NOW | RTLD_GLOBAL) == nullptr) {
    return std::unexpected{std::string{dlerror()}};
  }
  // the sanitizer runtimes abort a process that loads a library with RTLD_DEEPBIND
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
  constexpr int bind_flags = 0;
#else
  constexpr int bind_flags = RTLD_DEEPBIND;
#endif
  void *const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | bind_flags);
  if(handle == nullptr) {
    return std::unexpected{std::string{dlerror()}};
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return handle;
}

/**
 * Reads the version of the library.
 *
 * @param api the resolved functions
 *
 * @return the version text, or why the call failed
 */
[[nodiscard]] std::expected<std::string, std::string> version_of(Api const &api) {
  std::array<char, version_length> version{};
  if(auto const status = api.DEVICE_GetAPIVersion(version.data()); status != RSA_API::noError) {
    return std::unexpected{std::string{"DEVICE_GetAPIVersion: "} + api.DEVICE_GetErrorString(status)};
  }
  return std::string{version.data()};
}

/**
 * Loads through the loader and checks the version.
 *
 * @param loader how to load the functions
 *
 * @return the functions, or why they are not usable
 */
[[nodiscard]] std::expected<Api, std::string> load_checked(Loader loader) {
  auto loaded = loader();
  if(!loaded.has_value()) {
    return loaded;
  }
  auto const version = version_of(*loaded);
  if(!version.has_value()) {
    return std::unexpected{version.error()};
  }
  if(*version == version_with_doubled_blocks) {
    return std::unexpected{"RSA API 2.0.0096 is not supported: it delivers every IQ block twice"};
  }
  return loaded;
}

struct Loaded {
  std::mutex mutex;
  Loader loader = load_vendor_library;
  std::optional<std::expected<Api, std::string>> result; // the outcome of the first call since the loader was set
};

[[nodiscard]] Loaded &loaded() {
  static Loaded instance;
  return instance;
}

} // namespace

std::expected<Api, std::string> load_vendor_library() {
  std::string errors;
  std::expected<void *, std::string> handle = std::unexpected{std::string{}};
  std::string library;
  for(std::string const &candidate : library_candidates()) {
    handle = open_library(candidate);
    if(handle.has_value()) {
      library = candidate;
      break;
    }
    errors += (errors.empty() ? "" : "; ") + handle.error();
  }
  if(!handle.has_value()) {
    return std::unexpected{"cannot load the Tektronix RSA API (" + errors + "): install it from tek.com or set RFBENCH_RSA_API_LIBRARY to its path"};
  }
  Api result;
  std::string missing;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-macro-usage): dlsym gives void *; an X-macro over the function list
#define X(name)                                                                                                                                      \
  result.name = reinterpret_cast<decltype(result.name)>(dlsym(*handle, #name));                                                                      \
  if(result.name == nullptr && missing.empty()) {                                                                                                    \
    missing = #name;                                                                                                                                 \
  }
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-macro-usage)
  if(!missing.empty()) {
    return std::unexpected{missing + " not found in " + library};
  }
  return result;
}

void set_loader(Loader loader) {
  Loaded &state = loaded();
  std::scoped_lock const lock{state.mutex};
  state.loader = loader;
  state.result.reset();
}

std::expected<Api const *, std::string> api() {
  Loaded &state = loaded();
  std::scoped_lock const lock{state.mutex};
  if(!state.result.has_value()) {
    state.result = load_checked(state.loader);
  }
  if(!state.result->has_value()) {
    return std::unexpected{state.result->error()};
  }
  return &**state.result;
}

} // namespace rfbench::rsa
