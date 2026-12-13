// The device and discovery seam of the soapy plugin (doc/plugins/soapy.md): the SoapyDevice construction and open, the
// read-back of the identity, ranges and settings, the channel switch, and the driver.

#include "soapy_internal.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// A device name as a parameter or choice id: lower case, characters outside [a-z0-9_] become '_'.
std::string sanitize_id(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (char const character : name) {
    out += std::isalnum(static_cast<unsigned char>(character)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(character))) : '_';
  }
  return out;
}

// The sanitized ids of a list of device names, unique: two names that sanitize alike (e.g. "LNA-W" and "LNAP") get "_2",
// "_3" suffixes, so the schema never holds a duplicate id.
std::vector<std::string> unique_ids(std::vector<std::string> const &names) {
  std::vector<std::string> ids;
  ids.reserve(names.size());
  std::map<std::string, int> counts; // base id -> how many names sanitized to it so far
  for (std::string const &name : names) {
    std::string const base = sanitize_id(name);
    int const count = ++counts[base];
    ids.push_back(count == 1 ? base : base + "_" + std::to_string(count));
  }
  return ids;
}

bool in_range(double value, double low, double high) {
  return value >= low && value <= high; // false for NaN
}

// A value the device takes: the value when it is positive and inside the range, else the fallback clamped into it.
double fit(double value, SoapyRangeList const &ranges, double fallback) {
  auto const bounds = bounds_of(ranges);
  if (!bounds.has_value()) {
    return fallback;
  }
  if (value > 0 && in_range(value, bounds->min, bounds->max)) {
    return value;
  }
  return std::clamp(fallback, bounds->min, bounds->max);
}

// The Found entry one enumerated kwargs map describes: the address from the driver, serial and uri, and the label, which
// is the enumeration's name plus the serial, or its label when it carries no name — the plutosdr module's, which shows
// the transport in it (§6a).
Found found_entry(std::map<std::string, std::string> const &info, std::string const &driver) {
  auto const driver_it = info.find("driver");
  std::string const found_driver = driver_it != info.end() ? driver_it->second : driver;
  auto const serial_it = info.find("serial");
  std::string const serial = serial_it != info.end() ? serial_it->second : std::string{};
  auto const uri_it = info.find("uri");
  std::string const uri = uri_it != info.end() ? uri_it->second : std::string{};
  auto const name_it = info.find("name");
  auto const label_it = info.find("label");
  std::string label;
  if (name_it != info.end()) {
    label = name_it->second;
  } else if (label_it != info.end()) {
    label = label_it->second;
  } else {
    label = found_driver;
  }
  std::string address = "soapy:driver=" + found_driver;
  if (!serial.empty()) {
    address += ",serial=" + serial;
  }
  if (!uri.empty()) {
    address += ",uri=" + uri;
  }
  Found entry;
  entry.address = std::move(address);
  entry.label = std::move(label);
  if (!serial.empty()) {
    entry.label += " " + serial;
  }
  entry.serial = serial;
  return entry;
}

} // namespace

SoapyDevice::SoapyDevice(std::unique_ptr<Soapy> sdr, std::string const &format)
  : sdr(std::move(sdr)), stream_format(format), cs16(format == "CS16") {}

SoapyDevice::~SoapyDevice() {
  // No blocking wait: deactivate and close the stream and let the Soapy interface release the device (§2c).
  if (stream != nullptr) {
    (void)sdr->deactivate_stream(stream); // NOLINT(bugprone-unused-return-value): the destructor ends the session; a failed deactivate has no caller to report to
    sdr->close_stream(stream);
    stream = nullptr;
    stream_active = false;
  }
}

// §2c: identity, ranges, lists, the stream, the read-back.
Result<void> SoapyDevice::initialize(Progress &progress) {
  if (progress.stop_requested() != StopReason::none) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }
  driver_key = sdr->driver_key();
  hardware_key = sdr->hardware_key();
  auto const info = sdr->hardware_info();
  auto const info_serial = info.find("serial");
  serial = info_serial != info.end() ? info_serial->second : std::string{};
  auto const info_name = info.find("name");
  name = info_name != info.end() ? info_name->second : hardware_key;

  num_channels = sdr->num_channels(soapysdr_rx);
  if (num_channels == 0) {
    return std::unexpected{Error{.code = Code::device_error, .message = "the SDR reports no RX channel", .id = ""}};
  }
  read_ranges();

  // The open writes nothing (device model §4): it reads the LO the device holds and places the default window so
  // that the derivation's LO is exactly it (§3b step 3: lo = start − guard), so no setFrequency goes out and the LO
  // stays where the device holds it across open and close.
  frequency = fit(sdr->get_frequency(soapysdr_rx, channel), frequency_range, default_frequency_hz);
  double const open_guard = lo_guard_hz + (lo_guard_bins * default_rbw_hz / enbw_of(Window::rectangle));
  center_hz = frequency + open_guard + (default_span_hz / 2);
  span_hz = default_span_hz;
  rbw_target_hz = default_rbw_hz;
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if (!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  center_hz = derived.center;
  span_hz = derived.span;
  fft_size = derived.fft_size;
  stepped = derived.stepped;
  read_block = static_cast<std::size_t>(fft_size);
  prepare_trace();

  if (progress.stop_requested() != StopReason::none) { // a stop is seen between the open's steps (§2c)
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }

  // Read every setting back (§4); the settings sequence starts at 1.
  read_settings();
  build_schema();
  stream_sequence = settings_sequence;
  return {};
}

// Reads every setting of the current channel back from the device (§4).
void SoapyDevice::read_settings() {
  frequency = sdr->get_frequency(soapysdr_rx, channel);
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channel);
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channel);
  gain = sdr->get_gain(soapysdr_rx, channel);
  element_gains.clear();
  for (std::string const &element : gain_elements) {
    element_gains[element] = sdr->get_gain(soapysdr_rx, channel, element);
  }
  antenna = sdr->get_antenna(soapysdr_rx, channel);
  provenance_valid = false;
}

// Reads the ranges and the gain and antenna lists of the current channel and maps the schema ids back (§2c, §4).
void SoapyDevice::read_ranges() {
  frequency_range = sdr->frequency_range(soapysdr_rx, channel);
  sample_rate_range = sdr->sample_rate_range(soapysdr_rx, channel);
  bandwidth_range = sdr->bandwidth_range(soapysdr_rx, channel);
  gain_range = sdr->gain_range(soapysdr_rx, channel);
  gain_elements = sdr->list_gains(soapysdr_rx, channel);
  gain_ids = unique_ids(gain_elements);
  gain_element_ranges.assign(gain_elements.size(), SoapyRange{});
  gain_id_to_name.clear();
  for (auto const &[entry_index, element] : enumerate(gain_elements)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    gain_element_ranges[index] = sdr->gain_range(soapysdr_rx, channel, element);
    gain_id_to_name["gain." + gain_ids[index]] = element;
  }
  antennas = sdr->list_antennas(soapysdr_rx, channel);
  antenna_ids = unique_ids(antennas);
  antenna_id_to_name.clear();
  antenna_name_to_id.clear();
  for (auto const &[entry_index, antenna_name] : enumerate(antennas)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    antenna_id_to_name[antenna_ids[index]] = antenna_name;
    antenna_name_to_id[antenna_name] = antenna_ids[index];
  }
}

// Rebuilds the stream on another channel and re-reads what that channel reports (§4): the ranges, the gain elements, the
// antennas and the settings, so the schema describes the new channel. An idle device stays idle across it.
Result<void> SoapyDevice::switch_channel(std::size_t new_channel) {
  bool const was_active = stream_active;
  if (auto const torn = teardown_stream(); !torn.has_value()) {
    return std::unexpected(torn.error());
  }
  channel = new_channel;
  if (auto const opened = setup_and_activate(was_active); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  stream_sequence = 0; // the iq run restarts on the new channel
  read_ranges();
  read_settings();
  // The window the plugin holds is placed on the new channel too (§4): the derivation runs again on the new ranges.
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if (!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  std::string error_message;
  if (!apply_derivation(derived, error_message)) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + error_message, .id = ""}};
  }
  center_hz = derived.center;
  span_hz = derived.span;
  fft_size = derived.fft_size;
  stepped = derived.stepped;
  read_block = static_cast<std::size_t>(fft_size);
  prepare_trace();
  build_schema();
  stale_before_ns = 0; // the new stream has its own clock
  return {};
}

Result<std::unique_ptr<Device>> open_soapy(std::unique_ptr<Soapy> sdr, [[maybe_unused]] Host &host, Progress &progress,
                                           Clock const &clock, std::string const &stream_format) {
  auto device = std::make_unique<SoapyDevice>(std::move(sdr), stream_format);
  progress.busy_until(clock.now() + std::chrono::seconds(10), "opening the SDR");
  auto const initialized = device->initialize(progress);
  progress.not_busy();
  if (!initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  return device;
}

// ---- driver ----

SoapyDriver::SoapyDriver(EnumerateFn enumeration) : enumeration(enumeration) {}

std::string_view SoapyDriver::name() const {
  return "soapy";
}

std::vector<Found> SoapyDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for (std::string const &driver : drivers) {
    if (clock.now() >= context.deadline) {
      break; // discovery returns by the deadline with what it has (device model §10)
    }
    // Only the drivers in the list are enumerated, so no other module opens a device (§1).
    for (auto const &info : enumeration(driver)) {
      Found entry = found_entry(info, driver);
      entry.in_use = std::ranges::find(context.open, entry.address) != context.open.end();
      if (std::ranges::none_of(found, [&](Found const &existing) { return existing.address == entry.address; })) {
        found.push_back(std::move(entry));
      }
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> SoapyDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (parsed->plugin != "soapy") {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "not a soapy address: " + std::string{address}, .id = ""}};
  }
  if (!parsed->options.empty()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy has no address option " + parsed->options.begin()->first, .id = ""}};
  }
  // The locator is "driver=<driver>[,serial=<serial>][,uri=<uri>]" (doc/plugins/soapy.md §1, §6a).
  std::string driver;
  std::optional<std::string> serial;
  std::optional<std::string> uri;
  std::string const locator = parsed->locator;
  std::size_t start = 0;
  while (start <= locator.size()) {
    std::size_t const comma = locator.find(',', start);
    std::string_view const part = std::string_view{locator}.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if (!part.empty()) {
      auto const separator = part.find('=');
      if (separator != std::string_view::npos) {
        std::string const key{part.substr(0, separator)};
        std::string const value{part.substr(separator + 1)};
        if (key == "driver") {
          driver = value;
        } else if (key == "serial") {
          serial = value;
        } else if (key == "uri") {
          uri = value;
        } else {
          return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy has no locator key " + key, .id = ""}};
        }
      }
    }
    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
  if (driver.empty()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: the address names no driver", .id = ""}};
  }
  // Only the drivers the plugin lists are opened, so an address cannot reach another module's device (§1).
  if (std::ranges::find(drivers, driver) == drivers.end()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: the plugin does not open the driver " + driver, .id = ""}};
  }
  auto sdr = make_soapy_sdr(driver, serial, uri);
  if (!sdr.has_value()) {
    return std::unexpected(sdr.error());
  }
  // The RX wire format this driver keeps, decided by the measurements of soapy.md §5 and §6d.
  auto const format_it = stream_formats.find(driver);
  std::string const stream_format = format_it != stream_formats.end() ? format_it->second : std::string{"CF32"};
  return open_soapy(std::move(*sdr), host, progress, clock, stream_format);
}

} // namespace rfbench::plugins::soapy