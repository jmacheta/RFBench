// The device and discovery seam of the soapy plugin: the SoapyDevice construction and open, the read-back of the
// identity, ranges and settings, the channel switch, and the driver.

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

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

constexpr double plutosdr_min_rate_hz = 521000;

bool in_range(double value, double low, double high) {
  return value >= low && value <= high; // false for NaN
}

// The sensor ids of the status rows: the mapped ones, the rest the device's name sanitized like the gain elements'.
std::string sensor_id_of(std::string const &name) {
  if(name == "lms7_temp" || name == "ad9361-phy_temp0") {
    return "status.temperature";
  }
  if(name == "xadc_temp0") {
    return "status.board_temperature";
  }
  if(name == "clock_locked") {
    return "status.clock_locked";
  }
  if(name == "lo_locked") {
    return "status.lo_locked";
  }
  return "status." + unique_ids({name}).front();
}

// The value of one sensor read: a lock flag as a boolean, the rest as a real; nothing when the read failed or the text
// is not a number.
Value sensor_value_of(SoapySensorInfo const &info, std::optional<std::string> const &raw) {
  if(!raw.has_value()) {
    return Value{};
  }
  if(info.is_bool) {
    return Value{*raw == "true" || *raw == "1"};
  }
  auto const number = parse_number(*raw);
  return number.has_value() ? Value{*number} : Value{};
}

// A value the device takes: the value when it is positive and inside the range, else the fallback clamped into it.
double fit(double value, SoapyRangeList const &ranges, double fallback) {
  auto const bounds = bounds_of(ranges);
  if(!bounds.has_value()) {
    return fallback;
  }
  if(value > 0 && in_range(value, bounds->min, bounds->max)) {
    return value;
  }
  return std::clamp(fallback, bounds->min, bounds->max);
}

// The Found entry one enumerated kwargs map describes: the address from the driver, serial and uri, and the label,
// which is the enumeration's name plus the serial, or its label when it carries no name — the plutosdr module's, which
// shows the transport in it.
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
  if(name_it != info.end()) {
    label = name_it->second;
  } else if(label_it != info.end()) {
    label = label_it->second;
  } else {
    label = found_driver;
  }
  std::string address = "soapy:driver=" + found_driver;
  if(!serial.empty()) {
    address += ",serial=" + serial;
  }
  if(!uri.empty()) {
    address += ",uri=" + uri;
  }
  Found entry;
  entry.address = std::move(address);
  entry.label = std::move(label);
  if(!serial.empty()) {
    entry.label += " " + serial;
  }
  entry.serial = serial;
  return entry;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the wire format and the driver are strings the one caller names in order
SoapyDevice::SoapyDevice(std::unique_ptr<Soapy> sdr, std::string const &format, std::string driver_name, device::Clock const *host_clock)
    : sdr(std::move(sdr)), stream_format(format), cs16(format == "CS16"), driver(std::move(driver_name)), clock(host_clock) {}

SoapyDevice::~SoapyDevice() {
  // No blocking wait: deactivate and close the stream and let the Soapy interface release the device. The generator's
  // own destructor, run before sdr's, switches the output off.
  if(stream != nullptr) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): the destructor ends the session; a failed deactivate has no caller to report to
    (void)sdr->deactivate_stream(stream);
    sdr->close_stream(stream);
    stream = nullptr;
    stream_active = false;
  }
}

// Identity, ranges, lists, the stream, the read-back.
Result<void> SoapyDevice::initialize(Progress &progress) {
  if(progress.stop_requested() != StopReason::none) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }
  driver_key = sdr->driver_key();
  hardware_key = sdr->hardware_key();
  auto const info = sdr->hardware_info();
  auto info_serial = info.find("serial");
  if(info_serial == info.end()) {
    info_serial = info.find("boardSerialNumber"); // the Lime module's key
  }
  serial = info_serial != info.end() ? info_serial->second : std::string{};
  auto const info_name = info.find("name");
  name = info_name != info.end() ? info_name->second : hardware_key;
  // The libiio context info the module's getHardwareInfo carries: the parameters exist only when the keys are there.
  auto const info_hw_serial = info.find("hw_serial");
  if(info_hw_serial != info.end()) {
    hw_serial = info_hw_serial->second;
  }
  auto const info_fw_version = info.find("fw_version");
  if(info_fw_version != info.end()) {
    fw_version = info_fw_version->second;
  }

  num_channels = sdr->num_channels(soapysdr_rx);
  if(num_channels == 0) {
    return std::unexpected{Error{.code = Code::device_error, .message = "the SDR reports no RX channel", .id = ""}};
  }
  read_ranges();
  read_sensors(); // the lists and their info; the values come with the first read or poll
  auto transmitter = std::make_unique<Generator>(*sdr);
  if(transmitter->read_capabilities()) { // reads only
    // A Pluto keeps its TX LO and gain when a process is killed. A LimeSDR is not written here.
    if(driver_key == "PlutoSDR") {
      if(auto const off = transmitter->power_down(); !off.has_value()) {
        return std::unexpected(off.error());
      }
    }
    // The LMS7002M's receiver takes the transmitter's synthesizer while both LOs are equal and keeps its own, stale one
    // when the transmitter moves away.
    if(driver == "lime") {
      transmitter->retune_receiver = [this]() -> Result<void> {
        for(std::size_t const channel_index : stream_channels()) {
          if(auto const set = this->sdr->set_frequency(soapysdr_rx, channel_index, frequency); !set.has_value()) {
            return set;
          }
        }
        return {};
      };
    }
    generator = std::move(transmitter);
  }

  // The open writes nothing: it reads the LO the device holds and places the default window so that the derivation's LO
  // is exactly it (lo = start − guard), so no setFrequency goes out and the LO stays where the device holds it across
  // open and close.
  frequency = fit(sdr->get_frequency(soapysdr_rx, channel), frequency_range, default_frequency_hz);
  double const open_guard = lo_guard_hz + (lo_guard_bins * default_rbw_hz / enbw_of(Window::rectangle));
  center_hz = frequency + open_guard + (default_span_hz / 2);
  span_hz = default_span_hz;
  rbw_target_hz = default_rbw_hz;
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  center_hz = derived.center;
  span_hz = derived.span;
  fft_size = derived.fft_size;
  stepped = derived.stepped;
  read_block = static_cast<std::size_t>(fft_size);
  prepare_trace();

  if(progress.stop_requested() != StopReason::none) { // a stop is seen between the open's steps
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }

  // Read every setting back; the settings sequence starts at 1.
  read_settings();
  build_schema();
  stream_sequence = settings_sequence;
  return {};
}

// Reads every setting back from the device: the shared ones from the stream's first channel, the receivers' own from
// each of its channels.
void SoapyDevice::read_settings() {
  std::size_t const channel_index = stream_channels().front();
  frequency = sdr->get_frequency(soapysdr_rx, channel_index);
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channel_index);
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channel_index);
  for(auto const &[entry_index, receiver_channel] : enumerate(stream_channels())) {
    Receiver &receiver = receivers.at(static_cast<std::size_t>(entry_index));
    read_gains(static_cast<std::size_t>(entry_index));
    receiver.antenna = sdr->get_antenna(soapysdr_rx, receiver_channel);
  }
  read_receive_controls();
  provenance_valid = false;
}

// The overall gain and every element together: a write of one moves the others.
void SoapyDevice::read_gains(std::size_t slot) {
  std::size_t const channel_index = stream_channels()[slot];
  Receiver &receiver = receivers.at(slot);
  receiver.gain = sdr->get_gain(soapysdr_rx, channel_index);
  receiver.element_gains.clear();
  for(std::string const &element : gain_elements) {
    receiver.element_gains[element] = sdr->get_gain(soapysdr_rx, channel_index, element);
  }
}

// Reads the sensors the device lists with their info: the global list and the current RX channel's.
void SoapyDevice::read_sensors() {
  sensors.clear();
  for(std::string const &name : sdr->list_sensors()) {
    sensors.push_back(Sensor{.id = sensor_id_of(name), .name = name, .is_channel = false, .info = sdr->sensor_info(name), .value = {}});
  }
  for(std::string const &name : sdr->list_sensors(soapysdr_rx, channel)) {
    sensors.push_back(
        Sensor{.id = sensor_id_of(name), .name = name, .is_channel = true, .info = sdr->sensor_info(soapysdr_rx, channel, name), .value = {}});
  }
}

// Reads the receive controls the device carries: the corrections, the gain mode, the clocking, the settings and the
// libiio attributes. Each parameter exists when the device answers its read, so an attribute the device does not carry
// makes its parameter absent.
void SoapyDevice::read_receive_controls() {
  std::size_t const channel_index = stream_channels().front(); // what the device carries is read from the first channel
  has_dc_offset_mode = sdr->has_dc_offset_mode(soapysdr_rx, channel_index);
  has_dc_offset = sdr->has_dc_offset(soapysdr_rx, channel_index);
  has_iq_balance = sdr->has_iq_balance(soapysdr_rx, channel_index);
  has_gain_mode = sdr->has_gain_mode(soapysdr_rx, channel_index);
  for(auto const &[entry_index, receiver_channel] : enumerate(stream_channels())) {
    Receiver &receiver = receivers.at(static_cast<std::size_t>(entry_index));
    if(has_dc_offset_mode) {
      receiver.dc_offset_mode_auto = sdr->get_dc_offset_mode(soapysdr_rx, receiver_channel);
    }
    if(has_dc_offset) {
      receiver.dc_offset = sdr->get_dc_offset(soapysdr_rx, receiver_channel);
    }
    if(has_iq_balance) {
      receiver.iq_balance = sdr->get_iq_balance(soapysdr_rx, receiver_channel);
    }
    if(has_gain_mode) {
      receiver.gain_mode_auto = sdr->get_gain_mode(soapysdr_rx, receiver_channel);
    }
  }
  clock_sources = sdr->list_clock_sources();
  has_clocking = !clock_sources.empty();
  if(has_clocking) {
    clock_source = sdr->get_clock_source();
    reference_clock_rate_hz = sdr->get_reference_clock_rate();
    master_clock_rate_hz = sdr->get_master_clock_rate();
  }
  auto const oversampling_setting = sdr->read_device_setting("OVERSAMPLING");
  has_oversampling = oversampling_setting.has_value();
  if(has_oversampling) {
    oversampling = parse_int(*oversampling_setting).value_or(0);
  }
  auto const gfir_setting = sdr->read_setting(soapysdr_rx, channel_index, "ENABLE_GFIR_LPF");
  has_gfir = gfir_setting.has_value();
  if(has_gfir) {
    gfir_on = parse_number(*gfir_setting).value_or(-1) >= 0;
  }
  // The calibrate_rx action: offered when the device carries the CALIBRATE setting. The Lime module answers it for
  // every channel; the plutosdr module's readSetting is empty, so the action stays absent there.
  has_calibrate_rx = sdr->read_setting(soapysdr_rx, channel_index, "CALIBRATE").has_value();
  // The libiio rows (Pluto over ip:): each parameter exists when its attribute reads.
  auto const bb_dc = sdr->iio_device_attr_read("ad9361-phy", "bb_dc_offset_tracking_en");
  pluto_dc_offset_mode = bb_dc.has_value();
  if(pluto_dc_offset_mode) {
    bb_dc_offset_tracking = *bb_dc == "true" || *bb_dc == "1";
  }
  auto const quadrature = sdr->iio_device_attr_read("ad9361-phy", "quadrature_tracking_en");
  iq_tracking = quadrature.has_value() ? std::optional<bool>{*quadrature == "true" || *quadrature == "1"} : std::nullopt;
  auto const xo_correction = sdr->iio_device_attr_read("ad9361-phy", "xo_correction");
  freq_correction_present = xo_correction.has_value();
  if(xo_correction.has_value()) {
    freq_correction_value = parse_number(*xo_correction).value_or(0);
  }
  auto const rssi_value = sdr->iio_channel_attr_read("ad9361-phy", "voltage0", "rssi");
  rssi_present = rssi_value.has_value();
  if(rssi_present) {
    rssi = parse_number(*rssi_value);
  }
  auto const agc_setting = sdr->iio_channel_attr_read("ad9361-phy", "voltage0", "gain_control_mode");
  agc_libiio = agc_setting.has_value();
  if(agc_libiio) {
    agc_mode = *agc_setting;
  }
}

// Reads every sensor's value into the cache: what read() refreshes before it answers.
void SoapyDevice::refresh_sensors() {
  for(Sensor &sensor : sensors) {
    auto const raw = sensor.is_channel ? sdr->read_sensor(soapysdr_rx, channel, sensor.name) : sdr->read_sensor(sensor.name);
    Value const value = sensor_value_of(sensor.info, raw);
    if(value.index() != 0) { // a failed read keeps the last value, as the poll does
      sensor.value = value;
    }
  }
}

// The sensor poll: at most one read of every sensor per second of host clock; the values that differ go to
// Sink::changed, and no settings sequence rises (the sensors are not shapes_data).
void SoapyDevice::poll_sensors(device::Sink &sink) {
  auto const now = clock != nullptr ? clock->now() : std::chrono::steady_clock::now();
  auto const interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(sensor_poll_interval_s));
  // The minimum marks "never polled" (the first poll is due); subtracting it would overflow, so it is checked apart.
  if(last_sensor_poll != std::chrono::steady_clock::time_point::min() && now - last_sensor_poll < interval) {
    return;
  }
  last_sensor_poll = now;
  Values changed;
  for(Sensor &sensor : sensors) {
    auto const raw = sensor.is_channel ? sdr->read_sensor(soapysdr_rx, channel, sensor.name) : sdr->read_sensor(sensor.name);
    Value const value = sensor_value_of(sensor.info, raw);
    if(value.index() == 0) {
      continue; // a failed read keeps the last value
    }
    if(!same_value(sensor.value, value)) {
      sensor.value = value;
      changed.emplace_back(Id{sensor.id}, value);
    }
  }
  if(generator != nullptr) {
    bool const output = generator->reads_on();
    std::string const why = generator->fault();
    auto const count = generator->underruns();
    if(count != reported_underruns) {
      reported_underruns = count;
      changed.emplace_back("generator.underruns", value_of("generator.underruns"));
    }
    if(output != reported_output || why != reported_fault) { // a fault of the transmit thread
      if(output != reported_output) {                        // it switched the output off: the data's settings moved
        ++settings_sequence;
        provenance_valid = false;
      }
      reported_output = output;
      reported_fault = why;
      changed.emplace_back("generator.output", Value{output});
      changed.emplace_back("generator.fault", Value{why});
    }
  }
  if(!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
}

// Reads the ranges and the gain and antenna lists of the stream's first channel and maps the schema ids back: the
// schema describes the channel the reported values come from.
// ponytail: the second receiver takes the first's ranges and lists (one chip, equal channels); read them per channel for a
// device whose channels differ.
void SoapyDevice::read_ranges() {
  std::size_t const channel_index = stream_channels().front();
  frequency_range = sdr->frequency_range(soapysdr_rx, channel_index);
  sample_rate_range = sdr->sample_rate_range(soapysdr_rx, channel_index);
  if(driver_key == "PlutoSDR") {
    // Below 25/48 MS/s (read-back rounding included, hence the margin) SoapyPlutoSDR leaves the factor 8 to the FPGA's decimator and interpolator,
    // which the LibreSDR does not apply: the samples run at another rate than the one that reads back.
    for(SoapyRange &range : sample_rate_range) {
      range.min = std::max(range.min, plutosdr_min_rate_hz);
    }
    std::erase_if(sample_rate_range, [](SoapyRange const &range) { return range.max < range.min; });
  }
  bandwidth_range = sdr->bandwidth_range(soapysdr_rx, channel_index);
  gain_range = sdr->gain_range(soapysdr_rx, channel_index);
  gain_elements = sdr->list_gains(soapysdr_rx, channel_index);
  gain_ids = unique_ids(gain_elements);
  gain_element_ranges.assign(gain_elements.size(), SoapyRange{});
  gain_id_to_name.clear();
  for(auto const &[entry_index, element] : enumerate(gain_elements)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    gain_element_ranges[index] = sdr->gain_range(soapysdr_rx, channel_index, element);
    gain_id_to_name["gain." + gain_ids[index]] = element;
  }
  antennas = sdr->list_antennas(soapysdr_rx, channel_index);
  antenna_ids = unique_ids(antennas);
  antenna_id_to_name.clear();
  antenna_name_to_id.clear();
  for(auto const &[entry_index, antenna_name] : enumerate(antennas)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    antenna_id_to_name[antenna_ids[index]] = antenna_name;
    antenna_name_to_id[antenna_name] = antenna_ids[index];
  }
}

// The receiver write's path. When the rebuild on the new set fails, the previous set is
// rebuilt, so the values and the schema describe what runs; if that fails too, the next acquire sets the stream up.
Result<void> SoapyDevice::switch_stream(std::size_t new_channel, bool both_channels) {
  std::size_t const previous_channel = channel;
  bool const previous_mimo = mimo;
  channel = new_channel;
  mimo = both_channels; // both start at channel 0, whose sensors are read
  auto rebuilt = rebuild_stream();
  if(!rebuilt.has_value()) {
    channel = previous_channel;
    mimo = previous_mimo;
    if(auto const restored = rebuild_stream(); !restored.has_value()) {
      rebuilt.error().message += "; restoring the previous stream failed: " + restored.error().message;
    }
  }
  return rebuilt;
}

Result<void> SoapyDevice::derive_again() {
  Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(!derived.ok) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.rejection, .id = ""}};
  }
  std::string error_message;
  if(!apply_derivation(derived, error_message)) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + error_message, .id = ""}};
  }
  center_hz = derived.center;
  span_hz = derived.span;
  fft_size = derived.fft_size;
  stepped = derived.stepped;
  read_block = static_cast<std::size_t>(fft_size);
  prepare_trace();
  return {};
}

// The stream rebuild a receiver write runs: the stream is deactivated and closed, set up again on
// the channels it now runs on — activated when it was active, so an idle device stays idle — and everything the new
// channel set reports is re-read: the ranges, the gain elements, the antennas and the settings, the derivation's
// settings on them, and the schema.
Result<void> SoapyDevice::rebuild_stream() {
  bool const was_active = stream_active;
  if(auto const torn = teardown_stream(); !torn.has_value()) {
    return std::unexpected(torn.error());
  }
  if(auto const opened = setup_and_activate(was_active); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  read_ranges();
  read_sensors(); // the channel's sensor list can differ
  read_settings();
  // The window the plugin holds is placed on the new channels too: the derivation runs again on the new ranges. Its rate
  // write also restarts SoapyLMS7's streams, without which a receiver rebuilt under the running output mixes its channels.
  if(auto const derived = derive_again(); !derived.has_value()) {
    return derived;
  }
  build_schema();
  return {};
}

// SoapyLMS7 crashes when the TX stream is set up while the two-channel receiver runs: the LimeSDR's receiver stands
// still for it. A receiver that does not start again is left inactive, and the next acquire starts it or says why not.
Result<void> SoapyDevice::switch_generator_on() {
  bool const restart = driver == "lime" && stream_active;
  if(restart) {
    if(auto const deactivated = sdr->deactivate_stream(stream); !deactivated.has_value()) {
      return deactivated;
    }
    stream_active = false;
  }
  auto switched = generator->switch_on(sample_rate);
  if(restart && sdr->activate_stream(stream).has_value()) {
    stream_active = true;
    host_origin.reset();
  }
  return switched;
}

Result<std::unique_ptr<Device>> open_soapy(std::unique_ptr<Soapy> sdr, Host &host, Progress &progress, Clock const &clock,
                                           std::string const &stream_format, std::string const &driver) {
  // The AD9361 of a plutosdr unit left outside `fdd` (seen in `alert`) delivers constant data until the state is written
  // back. Only the Ethernet transport reaches it; elsewhere the read answers nothing.
  if(auto const mode = sdr->iio_device_attr_read("ad9361-phy", "ensm_mode"); mode.has_value() && *mode != "fdd") {
    auto const written = sdr->iio_device_attr_write("ad9361-phy", "ensm_mode", "fdd");
    host.log(Level::warning, "soapy: the AD9361 stood in " + *mode + (written.has_value() ? ", set to fdd" : ", and setting fdd failed"));
  }
  auto device = std::make_unique<SoapyDevice>(std::move(sdr), stream_format, driver, &clock);
  device->host = &host;
  progress.busy_until(clock.now() + std::chrono::seconds(10), "opening the SDR");
  auto const initialized = device->initialize(progress);
  progress.not_busy();
  if(!initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  return device;
}

// ---- driver ----

SoapyDriver::SoapyDriver(EnumerateFn enumeration) : enumeration(enumeration) {}

std::string_view SoapyDriver::name() const { return "soapy"; }

std::vector<Found> SoapyDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for(std::string const &driver : drivers) {
    if(clock.now() >= context.deadline) {
      break; // discovery returns by the deadline with what it has
    }
    // Only the drivers in the list are enumerated, so no other module opens a device.
    for(auto const &info : enumeration(driver)) {
      Found entry = found_entry(info, driver);
      entry.in_use = std::ranges::find(context.open, entry.address) != context.open.end();
      if(std::ranges::none_of(found, [&](Found const &existing) { return existing.address == entry.address; })) {
        found.push_back(std::move(entry));
      }
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> SoapyDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(parsed->plugin != "soapy") {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "not a soapy address: " + std::string{address}, .id = ""}};
  }
  if(!parsed->options.empty()) {
    return std::unexpected{
        Error{.code = Code::invalid_argument, .message = "soapy has no address option " + parsed->options.begin()->first, .id = ""}};
  }
  // The locator is "driver=<driver>[,serial=<serial>][,uri=<uri>]".
  std::string driver;
  std::optional<std::string> serial;
  std::optional<std::string> uri;
  std::string const locator = parsed->locator;
  std::size_t start = 0;
  while(start <= locator.size()) {
    std::size_t const comma = locator.find(',', start);
    std::string_view const part = std::string_view{locator}.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
    if(!part.empty()) {
      auto const separator = part.find('=');
      if(separator != std::string_view::npos) {
        std::string const key{part.substr(0, separator)};
        std::string const value{part.substr(separator + 1)};
        if(key == "driver") {
          driver = value;
        } else if(key == "serial") {
          serial = value;
        } else if(key == "uri") {
          uri = value;
        } else {
          return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy has no locator key " + key, .id = ""}};
        }
      }
    }
    if(comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
  if(driver.empty()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: the address names no driver", .id = ""}};
  }
  // Only the drivers the plugin lists are opened, so an address cannot reach another module's device.
  if(std::ranges::find(drivers, driver) == drivers.end()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: the plugin does not open the driver " + driver, .id = ""}};
  }
  auto sdr = make_soapy_sdr(driver, serial, uri);
  if(!sdr.has_value()) {
    return std::unexpected(sdr.error());
  }
  // The RX wire format this driver keeps, decided by the measurements.
  auto const format_it = stream_formats.find(driver);
  std::string const stream_format = format_it != stream_formats.end() ? format_it->second : std::string{"CF32"};
  return open_soapy(std::move(*sdr), host, progress, clock, stream_format, driver);
}

} // namespace rfbench::plugins::soapy
