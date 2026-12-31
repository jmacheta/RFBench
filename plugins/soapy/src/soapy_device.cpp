#include "soapy_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

std::vector<std::string> unique_ids(std::vector<std::string> const &names) {
  std::vector<std::string> ids;
  ids.reserve(names.size());
  std::map<std::string, int> counts; // base id -> names sanitized to it so far
  for(std::string const &name : names) {
    std::string base;
    for(char const character : name) {
      base += std::isalnum(static_cast<unsigned char>(character)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(character))) : '_';
    }
    int const count = ++counts[base];
    ids.push_back(count == 1 ? base : base + "_" + std::to_string(count));
  }
  return ids;
}

namespace {

constexpr double plutosdr_min_rate_hz = 521000;

// What tells the units of a driver apart in an address.
constexpr std::array unit_keys = {"serial", "uri", "addr"};

std::string sensor_id_of(std::string const &name) {
  if(name == "lms7_temp" || name == "ad9361-phy_temp0" || name == "RFIC_TEMP") {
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

// Nothing when the read failed or the text is not a number.
Value sensor_value_of(SoapySensorInfo const &info, std::optional<std::string> const &raw) {
  if(!raw.has_value()) {
    return Value{};
  }
  if(info.is_bool) {
    return Value{attribute_on(*raw)};
  }
  auto const number = parse_number(*raw);
  return number.has_value() ? Value{*number} : Value{};
}

// The fallback, moved into the ranges, when the value is outside them or not positive.
double fit(double value, SoapyRangeList const &ranges, double fallback) {
  return value > 0 && permits(ranges, value) ? value : nearest_permitted(ranges, fallback);
}

// "" when it has none.
std::string text_of(std::map<std::string, std::string> const &info, std::string const &key) {
  auto const found = info.find(key);
  return found == info.end() ? std::string{} : found->second;
}

// The plutosdr module gives no name: its label is used, which shows the transport.
Found found_entry(std::map<std::string, std::string> const &info, std::string const &driver) {
  Found entry;
  entry.address = "soapy:driver=" + driver;
  for(std::string const key : unit_keys) {
    bool const located = driver == "uhd" || key != "addr"; // SoapyLMS7 gives its USB id there
    if(std::string const value = text_of(info, key); located && !value.empty()) {
      entry.address += std::format(",{}={}", key, value);
    }
  }
  for(std::string const &label : {text_of(info, "name"), text_of(info, "label"), driver}) {
    entry.label = entry.label.empty() ? label : entry.label;
  }
  std::string const serial = text_of(info, "serial");
  if(!serial.empty() && !entry.label.contains(serial)) {
    entry.label += " " + serial;
  }
  entry.serial = serial;
  return entry;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the wire format and the driver are strings the one caller names in order
SoapyDevice::SoapyDevice(std::unique_ptr<Soapy> sdr, std::string const &format, std::string driver_name, device::Host &device_host,
                         device::Clock const &host_clock)
    : sdr(std::move(sdr)), host(device_host), stream_format(format), cs16(format == "CS16"), driver(std::move(driver_name)),
      profile(profile_of(driver)), clock(host_clock) {}

SoapyDevice::~SoapyDevice() {
  // No blocking wait. The generator's destructor, run before sdr's, switches the output off.
  if(stream != nullptr) {
    // NOLINTNEXTLINE(bugprone-unused-return-value): the destructor ends the session; a failed deactivate has no caller to report to
    (void)sdr->deactivate_stream(stream);
    sdr->close_stream(stream);
    stream = nullptr;
    stream_active = false;
  }
}

Result<void> SoapyDevice::initialize(Progress &progress) {
  if(progress.stop_requested() != StopReason::none) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }
  driver_key = sdr->driver_key();
  hardware_key = sdr->hardware_key();
  auto const info = sdr->hardware_info();
  for(char const *const key : {"serial", "boardSerialNumber", "mboard_serial"}) { // SoapyLMS7 has the second, SoapyUHD the third
    serial = serial.empty() ? text_of(info, key) : serial;
  }
  auto const info_name = info.find("name");
  name = info_name != info.end() ? info_name->second : hardware_key;
  if(!profile.label.empty()) {
    name = std::string{profile.label} + " " + hardware_key;
  }
  if(auto const text = text_of(info, "hw_serial"); !text.empty()) {
    hw_serial = text;
  }
  if(auto const text = text_of(info, "fw_version"); !text.empty()) {
    fw_version = text;
  }

  num_channels = sdr->num_channels(soapysdr_rx);
  if(num_channels == 0) {
    return std::unexpected{Error{.code = Code::device_error, .message = "the SDR reports no RX channel", .id = ""}};
  }
  read_ranges();
  read_sensors();
  auto transmitter = std::make_unique<Generator>(*sdr);
  if(profile.transmits && transmitter->read_capabilities()) { // reads only
    // A Pluto keeps its TX LO and gain when a process is killed. A LimeSDR is not written here.
    if(driver_key == "PlutoSDR") {
      if(auto const off = transmitter->power_down(); !off.has_value()) {
        return std::unexpected(off.error());
      }
    }
    // The LMS7002M's receiver takes the transmitter's synthesizer while both LOs are equal, and keeps its own, stale one when
    // the transmitter moves away.
    if(driver == "lime") {
      transmitter->retune_receiver = [this]() -> Result<void> {
        for(std::size_t const channel_index : stream_channels()) {
          if(auto const set = this->tune_receiver(channel_index, tuned_lo_hz); !set.has_value()) {
            return set;
          }
        }
        return {};
      };
    }
    generator = std::move(transmitter);
  }

  // The open writes nothing: the default window is placed so that its LO is the one the device holds.
  frequency = fit(sdr->get_frequency(soapysdr_rx, channel), frequency_range, default_frequency_hz);
  tuned_lo_hz = frequency;
  double const open_guard = profile.lo_guard_hz + (lo_guard_bins * default_rbw_hz / enbw_of(window));
  center_hz = frequency + open_guard + (default_span_hz / 2);
  span_hz = default_span_hz;
  rbw_target_hz = default_rbw_hz;
  auto derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(derived.has_value()) {
    derived = derive_window(center_hz + frequency - derived->lo, span_hz, rbw_target_hz);
  }
  if(!derived.has_value()) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.error(), .id = ""}};
  }
  center_hz = derived->center;
  span_hz = derived->span;
  fft_size = derived->fft_size;
  stepped = derived->stepped;
  prepare_trace();

  if(progress.stop_requested() != StopReason::none) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the open was cancelled", .id = ""}};
  }

  read_settings();
  build_schema();
  stream_sequence = settings_sequence;
  return {};
}

void SoapyDevice::read_settings() {
  std::size_t const channel_index = stream_channels().front();
  if(!stepped) { // a sweep leaves the device on its last step's LO
    frequency = sdr->get_frequency(soapysdr_rx, channel_index);
  }
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channel_index);
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channel_index);
  if(profile.cached && !held_settings_sent) {
    // The module's start values are not the device's, and some are none it could have: the first run sends these.
    if(auto const derived = derive_window(center_hz, span_hz, rbw_target_hz); derived.has_value()) {
      frequency = derived->lo;
      sample_rate = derived->rate;
      bandwidth = bandwidth_range.empty() ? 0 : derived->bandwidth;
    }
  }
  for(auto const &[entry_index, receiver_channel] : enumerate(stream_channels())) {
    Receiver &receiver = receivers.at(static_cast<std::size_t>(entry_index));
    read_gains(static_cast<std::size_t>(entry_index));
    receiver.antenna = sdr->get_antenna(soapysdr_rx, receiver_channel);
  }
  read_receive_controls();
  provenance_valid = false;
}

// A write of one gain moves the others.
void SoapyDevice::read_gains(std::size_t slot) {
  std::size_t const channel_index = stream_channels()[slot];
  Receiver &receiver = receivers.at(slot);
  receiver.gain = sdr->get_gain(soapysdr_rx, channel_index);
  receiver.element_gains.clear();
  for(std::string const &element : gain_elements) {
    receiver.element_gains[element] = sdr->get_gain(soapysdr_rx, channel_index, element);
  }
}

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

// A parameter exists when the device answers its read.
void SoapyDevice::read_receive_controls() {
  std::size_t const channel_index = stream_channels().front();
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
  if(has_ppm) {
    ppm = sdr->get_frequency_correction(soapysdr_rx, channel_index);
  }
  for(Switch &entry : switches) {
    entry.on = sdr->read_device_setting(entry.setting) == "true";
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
  // The plutosdr module's readSetting is empty, so the action stays absent there.
  has_calibrate_rx = sdr->read_setting(soapysdr_rx, channel_index, "CALIBRATE").has_value();
  auto const bb_dc = sdr->iio_device_attr_read("ad9361-phy", "bb_dc_offset_tracking_en");
  pluto_dc_offset_mode = bb_dc.has_value();
  if(pluto_dc_offset_mode) {
    bb_dc_offset_tracking = attribute_on(*bb_dc);
  }
  auto const quadrature = sdr->iio_device_attr_read("ad9361-phy", "quadrature_tracking_en");
  iq_tracking = quadrature.has_value() ? std::optional<bool>{attribute_on(*quadrature)} : std::nullopt;
  auto const xo_correction = sdr->iio_device_attr_read("ad9361-phy", "xo_correction");
  freq_correction_present = xo_correction.has_value();
  if(xo_correction.has_value()) {
    freq_correction_value = parse_number(*xo_correction).value_or(0);
  }
  rssi_present = agc_libiio = true;
  for(auto const &[entry_index, receiver_channel] : enumerate(stream_channels())) {
    Receiver &receiver = receivers.at(static_cast<std::size_t>(entry_index));
    auto const rssi = sdr->iio_channel_attr_read("ad9361-phy", phy_channel(receiver_channel), "rssi");
    rssi_present = rssi_present && rssi.has_value();
    receiver.rssi = rssi.has_value() ? parse_number(*rssi) : std::nullopt;
    auto const agc = sdr->iio_channel_attr_read("ad9361-phy", phy_channel(receiver_channel), "gain_control_mode");
    agc_libiio = agc_libiio && agc.has_value();
    receiver.agc_mode = agc.value_or("manual");
  }
}

Values SoapyDevice::changed_sensors() {
  Values changed;
  for(Sensor &sensor : sensors) {
    auto const raw = sensor.is_channel ? sdr->read_sensor(soapysdr_rx, channel, sensor.name) : sdr->read_sensor(sensor.name);
    Value const value = sensor_value_of(sensor.info, raw);
    if(value.index() != 0 && !same_value(sensor.value, value)) {
      sensor.value = value;
      changed.emplace_back(Id{sensor.id}, value);
    }
  }
  return changed;
}

// At most once per second of host clock.
void SoapyDevice::poll_sensors(device::Sink &sink) {
  auto const now = clock.now();
  auto const interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(sensor_poll_interval_s));
  // The minimum marks "never polled"; subtracting it would overflow.
  if(last_sensor_poll != std::chrono::steady_clock::time_point::min() && now - last_sensor_poll < interval) {
    return;
  }
  last_sensor_poll = now;
  Values changed = changed_sensors();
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

// ponytail: the second receiver takes the first's ranges and lists (one chip, equal channels); read them per channel for a
// device whose channels differ.
void SoapyDevice::read_ranges() {
  std::size_t const channel_index = stream_channels().front();
  frequency_range = sdr->frequency_range(soapysdr_rx, channel_index);
  sample_rate_range = sdr->sample_rate_range(soapysdr_rx, channel_index);
  if(driver_key == "PlutoSDR") {
    // Below 25/48 MS/s (read-back rounding included, hence the margin) SoapyPlutoSDR leaves the factor 8 to the FPGA's
    // decimator and interpolator, which the LibreSDR does not apply: the samples run at another rate than the one that reads back.
    for(SoapyRange &range : sample_rate_range) {
      range.min = std::max(range.min, plutosdr_min_rate_hz);
    }
    std::erase_if(sample_rate_range, [](SoapyRange const &range) { return range.max < range.min; });
  }
  bandwidth_range = sdr->bandwidth_range(soapysdr_rx, channel_index);
  // Not at every read: SoapyBladeRF answers the last one by switching the mode there and back.
  has_dc_offset_mode = sdr->has_dc_offset_mode(soapysdr_rx, channel_index);
  has_dc_offset = sdr->has_dc_offset(soapysdr_rx, channel_index);
  has_iq_balance = sdr->has_iq_balance(soapysdr_rx, channel_index);
  has_gain_mode = sdr->has_gain_mode(soapysdr_rx, channel_index);
  has_ppm = sdr->has_frequency_correction(soapysdr_rx, channel_index);
  switches.clear();
  for(Switch entry : {Switch{.id = "rf.bias_tee", .label = "Bias tee", .setting = std::string{profile.bias_tee}},
                      Switch{.id = "rf.digital_agc", .label = "Digital AGC", .setting = std::string{profile.digital_agc}}}) {
    if(!entry.setting.empty() && sdr->read_device_setting(entry.setting).has_value()) {
      switches.push_back(std::move(entry));
    }
  }
  gain_range = sdr->gain_range(soapysdr_rx, channel_index);
  gain_elements = sdr->list_gains(soapysdr_rx, channel_index);
  gain_ids = unique_ids(gain_elements);
  gain_element_ranges.assign(gain_elements.size(), SoapyRange{});
  gain_id_to_name.clear();
  for(auto const &[entry_index, element] : enumerate(gain_elements)) {
    auto const index = static_cast<std::size_t>(entry_index);
    gain_element_ranges[index] = sdr->gain_range(soapysdr_rx, channel_index, element);
    gain_id_to_name["gain." + gain_ids[index]] = element;
  }
  antennas = sdr->list_antennas(soapysdr_rx, channel_index);
  antenna_ids = unique_ids(antennas);
  antenna_id_to_name.clear();
  antenna_name_to_id.clear();
  for(auto const &[entry_index, antenna_name] : enumerate(antennas)) {
    auto const index = static_cast<std::size_t>(entry_index);
    antenna_id_to_name[antenna_ids[index]] = antenna_name;
    antenna_name_to_id[antenna_name] = antenna_ids[index];
  }
}

// When the rebuild fails, the previous set is rebuilt; if that fails too, the next acquire sets the stream up.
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
  auto const derived = derive_window(center_hz, span_hz, rbw_target_hz);
  if(!derived.has_value()) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + derived.error(), .id = ""}};
  }
  if(auto const applied = apply_derivation(*derived); !applied.has_value()) {
    return std::unexpected{Error{.code = Code::device_error, .message = "soapy: " + applied.error().message, .id = ""}};
  }
  center_hz = derived->center;
  span_hz = derived->span;
  fft_size = derived->fft_size;
  stepped = derived->stepped;
  prepare_trace();
  return {};
}

// An idle device stays idle.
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
  // The rate write also restarts SoapyLMS7's streams, without which a receiver rebuilt under the running output mixes its
  // channels.
  if(auto const derived = derive_again(); !derived.has_value()) {
    return derived;
  }
  build_schema();
  return {};
}

// SoapyLMS7 crashes when the TX stream is set up while the two-channel receiver runs: the receiver stands still for it.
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
  // An AD9361 left outside `fdd` (seen in `alert`) delivers constant data until the state is written back. Only the Ethernet
  // transport reaches it.
  if(auto const mode = sdr->iio_device_attr_read("ad9361-phy", "ensm_mode"); mode.has_value() && *mode != "fdd") {
    auto const written = sdr->iio_device_attr_write("ad9361-phy", "ensm_mode", "fdd");
    host.log(Level::warning, "soapy: the AD9361 stood in " + *mode + (written.has_value() ? ", set to fdd" : ", and setting fdd failed"));
  }
  auto device = std::make_unique<SoapyDevice>(std::move(sdr), stream_format, driver, host, clock);
  progress.busy_until(clock.now() + std::chrono::seconds(10), "opening the SDR");
  auto const initialized = device->initialize(progress);
  progress.not_busy();
  if(!initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  return device;
}

SoapyDriver::SoapyDriver(EnumerateFn enumeration) : enumeration(enumeration) {}

std::string_view SoapyDriver::name() const { return "soapy"; }

std::vector<Found> SoapyDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for(DriverProfile const &profile : driver_profiles()) {
    std::string const driver{profile.driver};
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
  // "driver=<driver>[,serial=<serial>][,uri=<uri>][,addr=<addr>]"
  std::string driver;
  std::map<std::string, std::string> unit;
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
        } else if(std::ranges::find(unit_keys, key) != unit_keys.end()) {
          unit[key] = value;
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
  // So that an address cannot reach another module's device.
  if(profile_of(driver).driver.empty()) {
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: the plugin does not open the driver " + driver, .id = ""}};
  }
  auto sdr = make_soapy_sdr(driver, unit);
  if(!sdr.has_value()) {
    return std::unexpected(sdr.error());
  }
  return open_soapy(std::move(*sdr), host, progress, clock, "CF32", driver);
}

} // namespace rfbench::plugins::soapy
