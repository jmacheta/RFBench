// The LibreVnaDevice: the command layer over Scpi, the open sequence and close (librevna.md §2, §2b).

#include "librevna_internal.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <tuple>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {


// The positions of the nine limit queries of read_identity.
constexpr std::size_t min_frequency = 0;
constexpr std::size_t max_frequency = 1;
constexpr std::size_t min_power = 2;
constexpr std::size_t max_power = 3;
constexpr std::size_t min_rbw = 4;
constexpr std::size_t max_rbw = 5;
constexpr std::size_t min_if_bandwidth = 6;
constexpr std::size_t max_if_bandwidth = 7;
constexpr std::size_t max_point_count = 8;

Error unsupported(std::string message) { return Error{.code = Code::unsupported, .message = "librevna: " + std::move(message), .id = ""}; }

} // namespace

LibreVnaDevice::LibreVnaDevice(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess> gui, Host &host,
                               LibreVnaOptions options)
    : scpi{std::move(stream), transport::ScpiDialect{.terminator = "\n", .error_query = "*ESR?", .errors = transport::ScpiErrors::event_status, .timeout = 5000ms, .abort_grace = 50ms}, [this] { return stop_requested(); }},
      gui{std::move(gui)}, host{host}, options{std::move(options)} {}

LibreVnaDevice::~LibreVnaDevice() {
  if (identified && connected_by_us) {
    send_ignored("DEV:DISC");
  }
  if (identified && gui != nullptr) {
    std::ignore = scpi.query("*ESR?"); // the reply shows the GUI has handled the disconnect before it is stopped
  }
  if (gui != nullptr) {
    gui->stop(gui_stop_grace);
  }
  remove_private_folder(options.private_folder);
}

bool LibreVnaDevice::stop_requested() const { return current != nullptr && current->stop_requested() != StopReason::none; }

Result<void> LibreVnaDevice::sleep_checked(std::chrono::milliseconds duration) {
  auto const end = std::chrono::steady_clock::now() + duration;
  while (std::chrono::steady_clock::now() < end) {
    if (stop_requested()) {
      return std::unexpected{Error{.code = Code::cancelled, .message = "librevna: stopped", .id = ""}};
    }
    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(slice, end - std::chrono::steady_clock::now()));
  }
  return {};
}

namespace {

Error refused(std::string_view command) {
  return device_error("refusing to send '" + std::string{command} + "': it is on the never-send list");
}

} // namespace

Result<std::string> LibreVnaDevice::ask(std::string_view query) {
  if (is_never_sent(query)) {
    return std::unexpected{refused(query)};
  }
  auto reply = scpi.query(query);
  if (!reply.has_value()) {
    return std::unexpected{to_device_error(reply.error())};
  }
  return std::move(reply.value());
}

Result<std::vector<double>> LibreVnaDevice::ask_numbers(std::initializer_list<std::string_view> queries) {
  std::vector<double> numbers;
  for (std::string_view const query : queries) {
    auto const reply = ask(query);
    if (!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    auto const number = parse_number(reply.value());
    if (!number.has_value()) {
      return std::unexpected{device_error("'" + std::string{query} + "' answers '" + reply.value() + "', not a number")};
    }
    numbers.push_back(number.value());
  }
  return numbers;
}

Result<double> LibreVnaDevice::ask_number(std::string_view query) {
  auto const numbers = ask_numbers({query});
  if (!numbers.has_value()) {
    return std::unexpected{numbers.error()};
  }
  return numbers.value().front();
}

Result<bool> LibreVnaDevice::ask_bool(std::string_view query) {
  auto const reply = ask(query);
  if (!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const flag = parse_bool(reply.value());
  if (!flag.has_value()) {
    return std::unexpected{device_error("'" + std::string{query} + "' answers '" + reply.value() + "', not TRUE or FALSE")};
  }
  return flag.value();
}

Result<void> LibreVnaDevice::check(std::string_view command) {
  if (is_never_sent(command)) {
    return std::unexpected{refused(command)};
  }
  if (auto const done = scpi.command(command); !done.has_value()) {
    return std::unexpected{to_device_error(done.error())};
  }
  return {};
}

Result<void> LibreVnaDevice::send(std::string_view command) {
  if (is_never_sent(command)) {
    return std::unexpected{refused(command)};
  }
  if (auto const done = scpi.write(command); !done.has_value()) {
    return std::unexpected{to_device_error(done.error())};
  }
  return {};
}

void LibreVnaDevice::send_ignored(std::string_view command) { std::ignore = send(command); }

Result<void> LibreVnaDevice::read_found_state() {
  auto const vna = ask_bool("VNA:ACQ:SINGLE?");
  auto const analyzer = ask_bool("SA:ACQ:SINGLE?");
  auto const connected = ask("DEV:CONN?");
  for (Error const *error : {vna.has_value() ? nullptr : &vna.error(), analyzer.has_value() ? nullptr : &analyzer.error(),
                             connected.has_value() ? nullptr : &connected.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  gui_state.single_vna = vna.value();
  gui_state.single_sa = analyzer.value();
  gui_state.connected = std::string{trim(connected.value())};
  if (gui == nullptr) { // the private GUI starts in a frequency sweep with linear spacing
    auto const sweep = ask("VNA:SWEEP?");
    auto const spacing = ask("VNA:SWEEPTYPE?");
    if (!sweep.has_value() || !spacing.has_value()) {
      return std::unexpected{sweep.has_value() ? spacing.error() : sweep.error()};
    }
    gui_state.sweep = std::string{trim(sweep.value())};
    gui_state.sweep_type = std::string{trim(spacing.value())};
  }
  return {};
}

Result<void> LibreVnaDevice::connect_device() {
  if (gui_state.connected != not_connected) {
    return {};
  }
  auto const list = ask("DEV:LIST?");
  if (!list.has_value()) {
    return std::unexpected{list.error()};
  }
  auto const entries = split_list(list.value());
  std::string serial;
  if (gui != nullptr) {
    auto const wanted = std::ranges::find_if(entries, [&](std::string const &entry) { return upper(entry) == upper(options.serial); });
    serial = wanted == entries.end() ? std::string{} : *wanted;
  } else if (!entries.empty()) {
    serial = entries.front();
  }
  if (serial.empty()) {
    return std::unexpected{Error{.code = Code::disconnected,
                                 .message = "librevna: no LibreVNA " + (options.serial.empty() ? std::string{} : options.serial + " ") +
                                            "on USB: LibreVNA-GUI lists '" + list.value() + "'",
                                 .id = ""}};
  }
  connected_by_us = true;
  // A LibreVNA connected soon after another session's disconnect, in any process, never starts its first sweep (Q19).
  if (auto const waited = sleep_checked(options.connect_delay); !waited.has_value()) {
    return waited;
  }
  if (auto const sent = send("DEV:CONN " + serial); !sent.has_value()) {
    return sent;
  }
  auto const answer = ask("DEV:CONN?");
  if (!answer.has_value()) {
    return std::unexpected{answer.error()};
  }
  if (auto const checked = scpi.check_errors(); !checked.has_value()) {
    return std::unexpected{to_device_error(checked.error())};
  }
  if (upper(trim(answer.value())) != upper(serial)) {
    return std::unexpected{Error{.code = Code::busy,
                                 .message = "librevna: LibreVNA-GUI cannot connect the LibreVNA " + serial +
                                            ", which another program may use: it answers '" + answer.value() + "'",
                                 .id = ""}};
  }
  return {};
}

Result<void> LibreVnaDevice::send_cls() { return send("*CLS"); }

Result<void> LibreVnaDevice::read_open_mode() {
  auto const reply = ask("DEV:MODE?");
  if (!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const active = mode_from_command(trim(reply.value()));
  if (!active.has_value()) {
    return std::unexpected{device_error("the GUI reports the mode '" + reply.value() + "', which this plugin does not know")};
  }
  return read_mode_state(active.value());
}

Result<void> LibreVnaDevice::read_running() {
  if (mode == Mode::gen) {
    return {};
  }
  auto const running = ask_bool(std::string{mode_prefix(mode)} + ":ACQ:RUN?");
  if (!running.has_value()) {
    return std::unexpected{running.error()};
  }
  sweeping = running.value();
  return {};
}

Result<void> LibreVnaDevice::read_identity() {
  auto const firmware_reply = ask("DEV:INF:FWREV?");
  auto const hardware_reply = ask("DEV:INF:HWREV?");
  if (!firmware_reply.has_value() || !hardware_reply.has_value()) {
    return std::unexpected{firmware_reply.has_value() ? hardware_reply.error() : firmware_reply.error()};
  }
  firmware = std::string{trim(firmware_reply.value())};
  hardware = std::string{trim(hardware_reply.value())};
  auto const numbers = ask_numbers({"DEV:INF:LIM:MINF?", "DEV:INF:LIM:MAXF?", "DEV:INF:LIM:MINPOW?", "DEV:INF:LIM:MAXPOW?", "DEV:INF:LIM:MINRBW?",
                                    "DEV:INF:LIM:MAXRBW?", "DEV:INF:LIM:MINIFBW?", "DEV:INF:LIM:MAXIFBW?", "DEV:INF:LIM:MAXP?"});
  if (!numbers.has_value()) {
    return std::unexpected{numbers.error()};
  }
  auto const &read = numbers.value();
  limits = Limits{.min_frequency_hz = read.at(min_frequency),
                  .max_frequency_hz = read.at(max_frequency),
                  .min_power_dbm = read.at(min_power),
                  .max_power_dbm = read.at(max_power),
                  .min_rbw_hz = read.at(min_rbw),
                  .max_rbw_hz = read.at(max_rbw),
                  .min_if_bandwidth_hz = read.at(min_if_bandwidth),
                  .max_if_bandwidth_hz = read.at(max_if_bandwidth),
                  .max_points = std::llround(read.at(max_point_count))};
  return {};
}

Result<void> LibreVnaDevice::open(Progress &progress) {
  Current const guard{*this, &progress};
  auto const idn = ask("*IDN?");
  if (!idn.has_value()) {
    return std::unexpected{idn.error()};
  }
  if (!is_librevna_idn(idn.value())) {
    return std::unexpected{unsupported("this is no LibreVNA-GUI: it answers '" + idn.value() + "' to *IDN?")};
  }
  identified = true;
  gui_version = split_list(idn.value()).back();
  for (auto const &step : {&LibreVnaDevice::send_cls, &LibreVnaDevice::read_found_state, &LibreVnaDevice::connect_device, &LibreVnaDevice::read_identity,
                           &LibreVnaDevice::read_open_mode, &LibreVnaDevice::read_running}) {
    if (auto const done = (this->*step)(); !done.has_value()) {
      return done;
    }
  }
  current_schema = build_schema(mode);
  last_status = std::chrono::steady_clock::now();
  host.log(Level::info, "librevna: opened " + current_schema.device_label + " in the " + std::string{mode_id(mode)} + " mode");
  return {};
}

} // namespace rfbench::plugins::librevna
