// The vendor library seam of the rsa plugin: loading the library and resolving its functions, and mapping its return
// codes to errors. Nothing here runs at module load or in discovery.

#include "rsa_internal.hpp"

#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#ifdef _WIN32
#  include <windows.h>

#  include <system_error>
#else
#  include <dlfcn.h>
#endif

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

std::vector<std::string> library_candidates() {
#ifdef _WIN32
  return {"RSA_API.dll", "C:\\Tektronix\\RSA_API\\lib\\x64\\RSA_API.dll"};
#else
  return {"libRSA_API.so", "/usr/local/lib/libRSA_API.so"};
#endif
}

namespace {

// Resolves one function pointer and remembers the first name that is missing (resolve_api).
struct Resolver {
  std::function<void *(char const *)> find_symbol;
  std::string missing;

  template <class Pointer> void resolve(Pointer &slot, char const *name) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the symbols are void *
    slot = reinterpret_cast<Pointer>(find_symbol(name));
    if (slot == nullptr && missing.empty()) {
      missing = std::string{name} + " not found";
    }
  }
};

#ifdef _WIN32
// Opens one candidate; its own directory holds the libraries it needs. The handle is never closed.
std::expected<void *, std::string> open_candidate(std::string const &path) {
  // the directory of a full path is searched too; a bare name goes through the default search order
  DWORD const flags = path.find('\\') != std::string::npos ? LOAD_WITH_ALTERED_SEARCH_PATH : 0;
  HMODULE const handle = LoadLibraryExA(path.c_str(), nullptr, flags);
  if (handle == nullptr) {
    return std::unexpected{path + ": " + std::system_category().message(static_cast<int>(GetLastError()))};
  }
  return static_cast<void *>(handle);
}

void *find_function(void *handle, char const *name) {
  return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(handle), name)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): GetProcAddress returns FARPROC
}
#else
void *find_function(void *handle, char const *name) {
  return dlsym(handle, name); // NOLINT(concurrency-mt-unsafe): the handle belongs to this open, no other thread uses it yet
}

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
  void *const handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | bind_flags); // NOLINT(misc-const-correctness): dlsym takes void *, the pointee stays non-const
  if (handle == nullptr) {
    return std::unexpected{std::string{dlerror()}};
  }
  // NOLINTEND(concurrency-mt-unsafe)
  return handle;
}
#endif

} // namespace

std::expected<Api, std::string>
resolve_api(std::function<void *(char const *)> find_symbol) { // NOLINT(performance-unnecessary-value-param): the signature is the public one
  Api api;
  Resolver resolver{.find_symbol = std::move(find_symbol), .missing = {}};
#define X(name) resolver.resolve(api.name, #name);
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  if (!resolver.missing.empty()) {
    return std::unexpected{resolver.missing};
  }
  return api;
}

device::Result<Api> load_vendor_library(std::vector<std::string> const &candidates) {
  std::string errors;
  for (std::string const &candidate : candidates) {
    auto handle = open_candidate(candidate);
    if (handle.has_value()) {
      auto api = resolve_api([&](char const *name) { return find_function(*handle, name); });
      if (api.has_value()) {
        return api.value();
      }
      handle = std::unexpected{api.error() + " in " + candidate};
    }
    errors += (errors.empty() ? "" : "; ") + handle.error();
  }
  return std::unexpected{device::Error{.code = device::Code::unsupported,
                                       .message = "cannot load the Tektronix RSA API (" + errors + "): install it from tek.com",
                                       .id = {}}};
}

// ---- vendor statuses ----

Kind classify(int status) {
  switch (status) {
  case v::errorNotConnected:
  case v::errorDisconnectedDeviceRemoved:
  case v::errorDisconnectedDeviceNodeChangedAndRemoved:
  case v::errorDisconnectedTimeoutWaitingForADcData:
  case v::errorDisconnectedIOBeginTransfer:
  case v::errorDisconnectedIOFinishTransfer:
    return Kind::disconnected;
  case v::errorIncompatibleFirmware:
  case v::errorOperationNotSupportedInSimMode:
    return Kind::unsupported;
  case v::errorTimeout:
    return Kind::timeout;
  case v::errorTransfer:
    return Kind::transfer;
  case v::errorParameter:
  case v::errorParameterTraceLength:
  case v::errorSpanIsLessThanRBW:
  case v::errorFrequencyOutOfRange:
    return Kind::rejecting;
  case v::errorGNSSNotInstalled:
  case v::errorGNSSNotEnabled:
  case v::errorExternalReferenceNotEnabled:
    return Kind::unavailable;
  default:
    return Kind::other;
  }
}

// A status that ends a write with an Error instead of rejecting entries.
bool ends_write(Kind kind) {
  return kind == Kind::disconnected || kind == Kind::unsupported || kind == Kind::timeout || kind == Kind::transfer;
}

Code code_of(Kind kind) {
  switch (kind) {
  case Kind::disconnected:
    return Code::disconnected;
  case Kind::unsupported:
    return Code::unsupported;
  case Kind::timeout:
    return Code::timeout;
  case Kind::transfer:
    return Code::io_error;
  case Kind::rejecting:
    return Code::invalid_argument;
  default:
    return Code::device_error;
  }
}

std::string status_text(Api const &api, std::string_view function, int status) {
  char const *text = api.DEVICE_GetErrorString(static_cast<v::ReturnStatus>(status));
  return "RSA " + std::string{function} + " failed: " + (text != nullptr ? text : "unknown status") + " (" + std::to_string(status) + ")";
}

Error status_error(Api const &api, std::string_view function, int status, Id id) {
  return Error{.code = code_of(classify(status)), .message = status_text(api, function, status), .id = std::move(id)};
}

// The error of one vendor call: nothing when the status was noError.
Result<void> RsaDevice::check(std::string_view function, int status, Id const &id) const {
  if (status == v::noError) {
    return {};
  }
  return std::unexpected{status_error(api, function, status, id)};
}

} // namespace rfbench::plugins::rsa
