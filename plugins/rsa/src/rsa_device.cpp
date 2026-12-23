// The device and discovery seam of the rsa plugin: the process-wide claim, the open that reads the connected unit, and
// the driver.

#include "rsa_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr auto claim_slice = 50ms;                    // the longest real-time wait without a stop check
constexpr auto claim_deadline = 30s;                  // the wait for a previous disconnect
constexpr auto connect_busy = 10s;                    // the busy window announced for a connect
constexpr auto busy_refresh = 5s;                     // the busy announcement of the wait is refreshed within it
constexpr std::uint16_t tektronix_vendor_id = 0x0699; // the Tektronix vendor id; the product ID is not matched

// A USB device is an RSA when its vendor is Tektronix, its product starts "RSA" and its serial is not empty.
bool is_rsa(transport::UsbDevice const &usb) { return usb.vendor_id == tektronix_vendor_id && usb.product.starts_with("RSA") && !usb.serial.empty(); }

// ---- the process-wide claim ----

enum class Phase : std::uint8_t { connecting, connected, disconnecting };

struct Claim {
  std::mutex mutex;
  std::condition_variable cv;
  std::optional<std::string> serial;
  Phase phase = Phase::connecting;
};

// Never destroyed: a detached disconnect thread may end after the static destructors ran.
Claim &claim() {
  static Claim &instance = *new Claim;
  return instance;
}

void release_claim() {
  Claim &claim_state = claim();
  {
    std::scoped_lock const lock{claim_state.mutex};
    claim_state.serial.reset();
  }
  claim_state.cv.notify_all();
}

void set_phase(Phase phase) {
  std::scoped_lock const lock{claim().mutex};
  claim().phase = phase;
}

} // namespace

RsaDevice::RsaDevice(Api api, std::string serial, Host &host, Clock const &clock) : api(api), serial(std::move(serial)), host(host), clock(clock) {}

RsaDevice::~RsaDevice() {
  set_phase(Phase::disconnecting);
  auto const close_sequence = [api = api, running = running, streaming = streaming, dpx_enabled = dpx_enabled] {
    if(streaming) {
      api.IQSTREAM_Stop();
    }
    if(dpx_enabled) {
      api.DPX_SetEnable(false);
    }
    if(running) {
      api.DEVICE_Stop();
    }
    api.DEVICE_Disconnect();
    release_claim();
  };
  // A thread that cannot start leaves the claim stuck, so the sequence then runs here.
  try {
    std::thread(close_sequence).detach();
  } catch(std::system_error const &) {
    close_sequence();
  }
}

// The open reads every value with the library's getters and changes nothing — no preset, no default, no output switched
// off.
Result<void> RsaDevice::initialize() {
  if(auto const checked = check("DEVICE_GetInfo", api.DEVICE_GetInfo(&info)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(text_of(info.serialNum) != serial) {
    return std::unexpected{Error{.code = Code::device_error,
                                 .message = "the analyzer reports the serial number " + std::string{text_of(info.serialNum)} + ", not " + serial,
                                 .id = {}}};
  }
  if(auto const checked = check("TRKGEN_GetHwInstalled", api.TRKGEN_GetHwInstalled(&generator_installed)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("GNSS_GetHwInstalled", api.GNSS_GetHwInstalled(&gnss_installed)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("CONFIG_GetMinCenterFreq", api.CONFIG_GetMinCenterFreq(&min_center_hz)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("CONFIG_GetMaxCenterFreq", api.CONFIG_GetMaxCenterFreq(&max_center_hz)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("SPECTRUM_GetLimits", api.SPECTRUM_GetLimits(&limits)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("IQBLK_GetMinIQBandwidth", api.IQBLK_GetMinIQBandwidth(&read_back.iq_min_bandwidth_hz)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("IQBLK_GetMaxIQBandwidth", api.IQBLK_GetMaxIQBandwidth(&read_back.iq_max_bandwidth_hz)); !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("IQSTREAM_GetMinAcqBandwidth", api.IQSTREAM_GetMinAcqBandwidth(&read_back.stream_min_bandwidth_hz));
     !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const checked = check("IQSTREAM_GetMaxAcqBandwidth", api.IQSTREAM_GetMaxAcqBandwidth(&read_back.stream_max_bandwidth_hz));
     !checked.has_value()) {
    return std::unexpected{checked.error()};
  }
  if(auto const refreshed = refresh(all_groups & ~power_group); !refreshed.has_value()) {
    return std::unexpected{refreshed.error()};
  }
  // The power rows exist only on a unit that answers POWER_GetStatus (the RSA507A answers 3502).
  if(int const status = api.POWER_GetStatus(&read_back.power); status == v::noError) {
    power_installed = true;
  } else if(ends_write(classify(status))) {
    return std::unexpected{status_error(api, "POWER_GetStatus", status)};
  }
  for(char const *id : acquisition_flag_ids) {
    acquisition_flags_reported.emplace_back(id, Value{false});
  }
  built_schema = build_schema();
  last_poll = clock.now();
  return {};
}

Result<std::unique_ptr<Device>> open_rsa(Api api, std::string_view serial, Host &host, Progress &progress, Clock const &clock) {
  Claim &claim_state = claim();
  // Take the claim; a disconnect still running is waited for.
  {
    std::unique_lock lock{claim_state.mutex};
    auto const deadline = clock.now() + claim_deadline;
    bool busy = false;
    SteadyTime busy_end{};
    while(claim_state.serial.has_value()) {
      if(claim_state.phase != Phase::disconnecting) {
        return std::unexpected{Error{.code = Code::busy, .message = "RSA " + *claim_state.serial + " is already open in this process", .id = {}}};
      }
      lock.unlock();
      auto const now = clock.now();
      if(progress.stop_requested() != StopReason::none) {
        if(busy) {
          progress.not_busy();
        }
        return std::unexpected{Error{.code = Code::cancelled, .message = "cancelled while waiting for the previous disconnect", .id = {}}};
      }
      if(now >= deadline) {
        if(busy) {
          progress.not_busy();
        }
        return std::unexpected{Error{.code = Code::busy, .message = "the previous disconnect has not finished", .id = {}}};
      }
      if(!busy || now + busy_refresh >= busy_end) {
        busy_end = now + connect_busy;
        progress.busy_until(busy_end, "waiting for the previous disconnect");
        busy = true;
      }
      lock.lock();
      claim_state.cv.wait_for(lock, claim_slice, [&] { return !claim_state.serial.has_value(); });
    }
    claim_state.serial = std::string{serial};
    claim_state.phase = Phase::connecting;
    lock.unlock();
    if(busy) {
      progress.not_busy();
    }
  }
  struct Release {
    bool armed = true;
    Release() = default;
    ~Release() {
      if(armed) {
        release_claim();
      }
    }
    Release(Release const &) = delete;
    Release &operator=(Release const &) = delete;
    Release(Release &&) = delete;
    Release &operator=(Release &&) = delete;
  } release;

  // The API version and the device search.
  std::array<char, v::DEVINFO_MAX_STRLEN + 1> version{};
  if(int const status = api.DEVICE_GetAPIVersion(version.data()); status != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_GetAPIVersion", status)};
  }
  if(std::string_view{version.data()} == "2.0.0096") {
    return std::unexpected{Error{.code = Code::unsupported, .message = "RSA API 2.0.0096 is not supported", .id = {}}};
  }
  int found = 0;
  std::array<int, v::DEVSRCH_MAX_NUM_DEVICES> ids{};
  std::array<std::array<char, v::DEVSRCH_SERIAL_MAX_STRLEN>, v::DEVSRCH_MAX_NUM_DEVICES> serials{};
  std::array<std::array<char, v::DEVSRCH_TYPE_MAX_STRLEN>, v::DEVSRCH_MAX_NUM_DEVICES> types{};
  if(int const status = api.DEVICE_Search(
         &found, ids.data(),
         // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-avoid-c-arrays,hicpp-avoid-c-arrays,modernize-avoid-c-arrays): the vendor signature takes C arrays, std::array's data() does not convert to them
         reinterpret_cast<char (*)[v::DEVSRCH_SERIAL_MAX_STRLEN]>(serials.data()),
         // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-avoid-c-arrays,hicpp-avoid-c-arrays,modernize-avoid-c-arrays): the vendor signature takes C arrays, std::array's data() does not convert to them
         reinterpret_cast<char (*)[v::DEVSRCH_TYPE_MAX_STRLEN]>(types.data()));
     status != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_Search", status)};
  }
  std::optional<int> device_id;
  for(auto const [index, found_serial] : enumerate(serials)) {
    if(found <= index) {
      break; // the library found fewer units than the table holds; a negative found ends the loop at the first entry
    }
    found_serial.back() = '\0';
    if(std::string_view{found_serial.data()} == serial) {
      device_id = ids[static_cast<std::size_t>(index)];
      break;
    }
  }
  if(!device_id.has_value()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "no RSA with the serial number " + std::string{serial}, .id = {}}};
  }

  // Connect to the unit.
  progress.busy_until(clock.now() + connect_busy, "connecting to the analyzer");
  int const connected = api.DEVICE_Connect(*device_id);
  progress.not_busy();
  if(connected != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_Connect", connected)};
  }
  release.armed = false; // the device owns the claim now; its destructor runs the close sequence on a failed open
  auto device = std::make_unique<RsaDevice>(api, std::string{serial}, host, clock);
  if(auto const opened = device->initialize(); !opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  set_phase(Phase::connected);
  return device;
}

std::optional<std::string> claimed_serial() {
  std::scoped_lock const lock{claim().mutex};
  return claim().serial;
}

bool disconnect_pending() {
  std::scoped_lock const lock{claim().mutex};
  return claim().serial.has_value() && claim().phase == Phase::disconnecting;
}

bool wait_until_released(std::chrono::milliseconds timeout) {
  Claim &claim_state = claim();
  std::unique_lock lock{claim_state.mutex};
  return claim_state.cv.wait_for(lock, timeout, [&] { return !claim_state.serial.has_value(); });
}

// ---- driver ----

RsaDriver::RsaDriver(std::move_only_function<Result<Api>()> loader, std::function<std::vector<transport::UsbDevice>()> list_usb)
    : loader(std::move(loader)), list_usb(std::move(list_usb)) {}

std::string_view RsaDriver::name() const { return "rsa"; }

std::vector<Found> RsaDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  auto const held = claimed_serial();
  for(transport::UsbDevice const &usb : context.usb) {
    if(!is_rsa(usb) || std::ranges::any_of(found, [&](Found const &entry) { return entry.serial == usb.serial; })) {
      continue;
    }
    Found result;
    result.address = "rsa:" + usb.serial;
    result.label = "Tektronix " + usb.product + " " + usb.serial;
    result.serial = usb.serial;
    result.in_use = std::ranges::find(context.open, result.address) != context.open.end() || (held.has_value() && *held == usb.serial);
    found.push_back(std::move(result));
  }
  return found;
}

Result<std::unique_ptr<Device>> RsaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  if(parsed->plugin != "rsa") {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "not an rsa address: " + std::string{address}, .id = {}}};
  }
  if(!parsed->options.empty()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "rsa has no address option " + parsed->options.begin()->first, .id = {}}};
  }
  std::string const &unit_serial = parsed->locator;
  auto const usb_devices = list_usb();
  if(!std::ranges::any_of(usb_devices, [&](transport::UsbDevice const &device) { return is_rsa(device) && device.serial == unit_serial; })) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "no RSA with the serial number " + unit_serial, .id = {}}};
  }
  if(!api.has_value()) {
    auto loaded = loader();
    if(!loaded.has_value()) {
      return std::unexpected{loaded.error()};
    }
    api = loaded.value();
  }
  return open_rsa(api.value(), unit_serial, host, progress, clock);
}

bool RsaDriver::wait_until_released(std::chrono::milliseconds timeout) { return rsa::wait_until_released(timeout); }

} // namespace rfbench::plugins::rsa
