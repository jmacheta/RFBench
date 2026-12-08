// The LibreVNA driver: it starts LibreVNA-GUI headless as a SCPI server on a free local port, with a private configuration so that the user's
// own settings stay untouched, and drives it with the generic SCPI helper. The GUI's spectrum analyzer mode is spectrum.v1 and its generator
// mode signal_source.v1 (port 1); the two modes exclude each other, and the VNA mode, which transmits from both ports, is never entered. An
// address is librevna:<serial>[?record=<file>] for a device, or librevna:replay=<file> for a recorded session, which starts no GUI.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"
#include "rfbench/transport/process.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/tcp_socket.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::driver::fail;
using rfbench::driver::Outcome;
using rfbench::driver::Result;
namespace transport = rfbench::transport;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint16_t usb_vendor_id = 0x1209;
constexpr std::uint16_t usb_product_id = 0x4121;
constexpr std::string_view gui_name = "LibreVNA-GUI";
constexpr std::chrono::milliseconds gui_start_time = 10s; // until its SCPI server accepts a connection
constexpr std::chrono::milliseconds connect_attempt_time = 100ms;
constexpr std::chrono::milliseconds poll_interval = 20ms; // between two SA:ACQ:FIN? while a sweep runs
constexpr std::uint32_t sweep_points = 1001;              // the GUI's spectrum analyzer sweeps 1001 points over any span of 1 kHz or more
constexpr std::uint64_t spectrum_fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR;
constexpr std::uint64_t source_fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
constexpr std::array<char const *, 3> capabilities{RFBENCH_SPECTRUM_V1, RFBENCH_SIGNAL_SOURCE_V1, nullptr};
constexpr std::array<char const *, 2> spectrum_mode{RFBENCH_SPECTRUM_V1, nullptr};
constexpr std::array<char const *, 2> generator_mode{RFBENCH_SIGNAL_SOURCE_V1, nullptr};

// The GUI's detectors by their SCPI names.
constexpr std::array<std::pair<std::string_view, RfbenchDetector>, 5> detectors{{
    {"+PEAK", RFBENCH_DETECTOR_PEAK},
    {"-PEAK", RFBENCH_DETECTOR_NEGATIVE_PEAK},
    {"NORMAL", RFBENCH_DETECTOR_NORMAL},
    {"SAMPLE", RFBENCH_DETECTOR_SAMPLE},
    {"AVERAGE", RFBENCH_DETECTOR_AVERAGE},
}};

// The private configuration: the GUI connects to no device by itself, and starts every source at its lowest level.
constexpr std::string_view gui_configuration = "[General]\n"
                                               "Startup.ConnectToFirstDevice=false\n"
                                               "Startup.DefaultSweep.excitation=-40\n"
                                               "Startup.Generator.level=-40\n";

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/**
 * Turns a failure of the transport into the driver's.
 *
 * @param error what the transport reported
 *
 * @return the failure
 */
[[nodiscard]] std::unexpected<rfbench::driver::Failure> from_transport(transport::Error const &error) {
  switch(error.status) {
  case transport::Status::timeout:
    return fail(RFBENCH_ERROR_TIMEOUT, error.message);
  case transport::Status::disconnected:
    return fail(RFBENCH_ERROR_DISCONNECTED, "LibreVNA-GUI is gone: " + error.message);
  case transport::Status::in_use:
    return fail(RFBENCH_ERROR_IN_USE, error.message);
  case transport::Status::aborted:
    return fail(RFBENCH_ERROR_ABORTED, error.message);
  case transport::Status::device:
  case transport::Status::failed:
    break;
  }
  return fail(RFBENCH_ERROR_DEVICE, error.message);
}

/**
 * Reads a number.
 *
 * @param text the text, e.g. "4.3392e+08"
 *
 * @return the number, or nothing when the whole text is not one
 */
[[nodiscard]] std::optional<double> parse_number(std::string_view text) {
  double value = nan;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

/**
 * Finds LibreVNA-GUI: on the PATH, else where its Linux build is usually put.
 *
 * @return the executable, or nothing when it is not installed
 */
[[nodiscard]] std::optional<std::filesystem::path> find_gui() {
  std::vector<std::filesystem::path> folders;
  if(char const *const path = std::getenv("PATH"); path != nullptr) { // NOLINT(concurrency-mt-unsafe): nothing sets the environment
    for(std::string_view rest{path}; !rest.empty();) {
      auto const colon = rest.find(':');
      folders.emplace_back(rest.substr(0, colon));
      rest.remove_prefix(colon == std::string_view::npos ? rest.size() : colon + 1);
    }
  }
  if(char const *const home = std::getenv("HOME"); home != nullptr) { // NOLINT(concurrency-mt-unsafe): nothing sets the environment
    folders.push_back(std::filesystem::path{home} / ".local/bin");
  }
  folders.insert(folders.end(), {"/usr/local/bin", "/usr/bin", "/opt/LibreVNA-GUI"});
  for(auto const &folder : folders) {
    std::filesystem::path const candidate = folder / gui_name;
    if(!folder.empty() && ::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
  }
  return std::nullopt;
}

/**
 * Finds a TCP port on the loopback interface that nobody listens on.
 *
 * @return the port, or nothing when the system gives none
 */
[[nodiscard]] std::optional<std::uint16_t> free_port() {
  int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if(fd < 0) {
    return std::nullopt;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t size = sizeof(address);
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes a sockaddr
  bool const found = ::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0 &&
                     ::getsockname(fd, reinterpret_cast<sockaddr *>(&address), &size) == 0;
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  ::close(fd);
  return found ? std::optional{ntohs(address.sin_port)} : std::nullopt;
}

// LibreVNA-GUI as this driver runs it, and the folder of its private configuration; both go when the object goes.
struct Gui {
  std::filesystem::path folder;
  std::optional<transport::ChildProcess> process;

  Gui() = default;
  Gui(Gui const &) = delete;
  Gui &operator=(Gui const &) = delete;
  Gui(Gui &&) = delete;
  Gui &operator=(Gui &&) = delete;
  ~Gui() {
    process.reset();         // stops it before its folder goes
    std::error_code ignored; // a folder that cannot be removed stays in the temporary directory
    std::filesystem::remove_all(folder, ignored);
  }
};

/**
 * Starts LibreVNA-GUI headless for one device and connects to its SCPI server.
 *
 * @param gui the GUI to fill
 * @param serial the device's serial number, the only device the GUI may connect to
 *
 * @return the connection, or why there is none
 */
[[nodiscard]] Outcome<std::unique_ptr<transport::Stream>> start_gui(Gui &gui, std::string const &serial) {
  auto const program = find_gui();
  if(!program.has_value()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "LibreVNA-GUI is not installed: it is on no folder of PATH, nor in ~/.local/bin or /opt/LibreVNA-GUI");
  }
  std::error_code error;
  std::string pattern = (std::filesystem::temp_directory_path(error) / "rfbench-librevna-XXXXXX").string();
  if(error || ::mkdtemp(pattern.data()) == nullptr) {
    return fail(RFBENCH_ERROR_INTERNAL, "cannot make a folder for LibreVNA-GUI's configuration");
  }
  gui.folder = pattern;
  std::filesystem::create_directories(gui.folder / "LibreVNA", error);
  std::ofstream{gui.folder / "LibreVNA/LibreVNA-GUI.conf"} << gui_configuration;
  auto const port = free_port();
  if(!port.has_value()) {
    return fail(RFBENCH_ERROR_INTERNAL, "no free TCP port for LibreVNA-GUI's SCPI server");
  }
  std::string const home = gui.folder.string();
  auto started =
      transport::ChildProcess::start(*program, {"--no-gui", "--port", std::to_string(*port), "--device", serial},
                                     {"XDG_CONFIG_HOME=" + home, "XDG_DATA_HOME=" + home, "XDG_CACHE_HOME=" + home, "QT_QPA_PLATFORM=offscreen"});
  if(!started.has_value()) {
    return from_transport(started.error());
  }
  gui.process.emplace(*std::move(started));
  auto const deadline = std::chrono::steady_clock::now() + gui_start_time;
  while(true) {
    auto connected = transport::TcpSocket::connect("127.0.0.1", *port, connect_attempt_time);
    if(connected.has_value()) {
      return std::make_unique<transport::TcpSocket>(*std::move(connected));
    }
    if(!gui.process->is_running()) {
      return fail(RFBENCH_ERROR_DEVICE, program->string() + " ended before its SCPI server started");
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "LibreVNA-GUI's SCPI server did not start: " + connected.error().message);
    }
    std::this_thread::sleep_for(connect_attempt_time);
  }
}

enum class Mode : std::uint8_t { spectrum, generator };

// An open LibreVNA.
class LibreVna {
public:
  /**
   * Makes an instrument over a SCPI session with LibreVNA-GUI: it switches the outputs off, enters the spectrum analyzer mode, connects the
   * device and reads its limits and settings.
   *
   * @param stream the connection to the GUI's SCPI server
   * @param gui the GUI, nullptr for a replay
   * @param host the engine's services
   * @param serial the device to connect, empty for the first one the GUI lists
   *
   * @return the instrument, or why the device cannot be used
   */
  [[nodiscard]] static Outcome<std::unique_ptr<LibreVna>> make(std::unique_ptr<transport::Stream> stream, std::unique_ptr<Gui> gui,
                                                               RfbenchHost const *host, std::string serial);

  LibreVna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<Gui> gui, RfbenchHost const *host);
  LibreVna(LibreVna const &) = delete;
  LibreVna &operator=(LibreVna const &) = delete;
  LibreVna(LibreVna &&) = delete;
  LibreVna &operator=(LibreVna &&) = delete;

  /** Switches the outputs off, disconnects the device and stops the GUI. */
  ~LibreVna();

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument.
   *
   * @return 2
   */
  [[nodiscard]] static std::uint32_t capability_count() noexcept { return 2; }

  /**
   * Fills the info of one instance; the analyzer and the generator instances are active only in their mode.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info);

  /**
   * Returns one instance: the instrument as its own instance self, with its table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Ends the call that runs: its reads and polls stop within 10 ms; a sweep that runs ends by itself. */
  void abort() noexcept { gate.abort(); }

  /**
   * Switches the generator and the tracking generator off, in either mode.
   *
   * @return success, or why the GUI did not take it
   */
  Result outputs_off();

  /**
   * Fills the spectrum limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the requested spectrum groups, switching to the spectrum analyzer mode, and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, WRONG_MODE for a read in the generator mode, or why the request was refused
   */
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Takes one sweep: starts a single sweep, polls until it is finished and reads the trace. A timeout leaves the sweep running, and the next
   * call waits for it.
   *
   * @param timeout_ns the time allowed
   * @param trace the trace to fill
   * @param applied the settings of the sweep
   *
   * @return success, TIMEOUT, ABORTED, WRONG_MODE in the generator mode, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

  /**
   * Fills the signal source's limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSignalSourceLimits &limits) const;

  /**
   * Applies the requested source groups, switching to the generator mode; the output goes on after the frequency and the level are set, and
   * off before anything else.
   *
   * @param requested the groups to change
   * @param applied the source's settings now
   *
   * @return success, WRONG_MODE for a read in the spectrum analyzer mode, or why the request was refused
   */
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

private:
  // A trace read that did not fit the engine's buffer, delivered by the next acquire.
  struct Ready {
    std::vector<float> levels;
    double start_hz;
    double stop_hz;
    std::int64_t start_ns;
    std::int64_t end_ns;
  };

  transport::Scpi scpi;
  std::unique_ptr<Gui> gui;
  RfbenchHost const *host;
  rfbench::driver::AbortGate gate;
  std::string serial;
  std::string firmware;
  std::string hardware;
  RfbenchRange frequency_hz{};
  RfbenchRange level_dbm{};
  RfbenchRange rbw_hz{};
  Mode mode = Mode::spectrum;
  double center_hz = nan;
  double span_hz = nan;
  double resolution_hz = nan;
  RfbenchDetector detector = RFBENCH_DETECTOR_PEAK;
  double source_frequency_hz = nan;
  double source_level_dbm = nan;
  bool output_on = false;
  std::uint64_t generation = 1;
  std::optional<std::int64_t> sweep_start_ns; // a single sweep was started and its trace is not read yet
  std::optional<Ready> ready;

  using Call = rfbench::driver::AbortGate::Call;

  /**
   * Sends a command and checks it.
   *
   * @param text the command
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result command(std::string const &text);

  /**
   * Sends a query.
   *
   * @param text the query
   *
   * @return the reply, or the failure
   */
  [[nodiscard]] Outcome<std::string> query(std::string const &text);

  /**
   * Sends a query whose reply is a number.
   *
   * @param text the query
   *
   * @return the number, or the failure
   */
  [[nodiscard]] Outcome<double> number(std::string const &text);

  /**
   * Reads the spectrum analyzer's frequency range, RBW and detector.
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result read_spectrum();

  /**
   * Switches modes, the generator's output off first, and tells the engine.
   *
   * @param next the mode to enter
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result enter(Mode next);

  /**
   * Copies the spectrum settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /**
   * Copies the source settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;
};

LibreVna::LibreVna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<Gui> gui, RfbenchHost const *host)
    : scpi{std::move(stream),
           {.terminator = "\n", .error_query = "*ESR?", .errors = transport::ScpiErrors::event_status, .timeout = 5s},
           [this] { return gate.aborted(); }},
      gui{std::move(gui)}, host{host} {}

LibreVna::~LibreVna() {
  Call const call{gate};
  std::ignore = outputs_off(); // a GUI that is gone has stopped the device's outputs with it
  std::ignore = scpi.write("DEV:DISC");
}

Outcome<std::unique_ptr<LibreVna>> LibreVna::make(std::unique_ptr<transport::Stream> stream, std::unique_ptr<Gui> gui, RfbenchHost const *host,
                                                  std::string serial) {
  auto instrument = std::make_unique<LibreVna>(std::move(stream), std::move(gui), host);
  LibreVna &self = *instrument;
  Call const call{self.gate};
  auto const identity = self.query("*IDN?");
  if(!identity.has_value()) {
    return std::unexpected{identity.error()};
  }
  if(!identity->starts_with("LibreVNA,LibreVNA-GUI,")) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "this is no LibreVNA-GUI: it answers '" + *identity + "' to *IDN?");
  }
  // the known state before the device is connected: outputs off, and the spectrum analyzer mode, so that no VNA sweep ever starts
  for(char const *text : {"GEN:PORT 0", "SA:TRACK:EN FALSE", "DEV:MODE SA", "SA:ACQ:SINGLE TRUE"}) {
    if(auto const sent = self.command(text); !sent.has_value()) {
      return std::unexpected{sent.error()};
    }
  }
  auto const listed = self.query("DEV:LIST?");
  if(!listed.has_value()) {
    return std::unexpected{listed.error()};
  }
  std::string_view const list = *listed;
  std::string_view const first = list.substr(0, list.find(','));
  if(serial.empty()) {
    serial = first;
  }
  if(first.empty() || list.find(serial) == std::string_view::npos) {
    return fail(RFBENCH_ERROR_DISCONNECTED, "no LibreVNA " + serial + " on USB: LibreVNA-GUI lists '" + std::string{list} + "'");
  }
  // a device that another program uses fails DEV:CONN, and DEV:CONN? tells it better than the event status
  if(auto const sent = self.scpi.write("DEV:CONN " + serial); !sent.has_value()) {
    return from_transport(sent.error());
  }
  auto const connected = self.query("DEV:CONN?");
  if(!connected.has_value()) {
    return std::unexpected{connected.error()};
  }
  if(*connected != serial) {
    return fail(RFBENCH_ERROR_IN_USE,
                "LibreVNA-GUI cannot connect the LibreVNA " + serial + ", which another program may use: it answers '" + *connected + "'");
  }
  if(auto const checked = self.scpi.check_errors(); !checked.has_value()) {
    return from_transport(checked.error());
  }
  self.serial = serial;
  for(auto const &[text, target] : {std::pair{"DEV:INF:FWREV?", &self.firmware}, std::pair{"DEV:INF:HWREV?", &self.hardware}}) {
    auto reply = self.query(text);
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    *target = *std::move(reply);
  }
  for(auto const &[text, target] : {std::pair{"DEV:INF:LIM:MINF?", &self.frequency_hz.min}, std::pair{"DEV:INF:LIM:MAXF?", &self.frequency_hz.max},
                                    std::pair{"DEV:INF:LIM:MINPOW?", &self.level_dbm.min}, std::pair{"DEV:INF:LIM:MAXPOW?", &self.level_dbm.max},
                                    std::pair{"DEV:INF:LIM:MINRBW?", &self.rbw_hz.min}, std::pair{"DEV:INF:LIM:MAXRBW?", &self.rbw_hz.max},
                                    std::pair{"GEN:FREQ?", &self.source_frequency_hz}, std::pair{"GEN:LVL?", &self.source_level_dbm}}) {
    auto const value = self.number(text);
    if(!value.has_value()) {
      return std::unexpected{value.error()};
    }
    *target = *value;
  }
  if(auto const read = self.read_spectrum(); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  return instrument;
}

Result LibreVna::command(std::string const &text) {
  auto const sent = scpi.command(text);
  if(!sent.has_value()) {
    return from_transport(sent.error());
  }
  return {};
}

Outcome<std::string> LibreVna::query(std::string const &text) {
  auto reply = scpi.query(text);
  if(!reply.has_value()) {
    return from_transport(reply.error());
  }
  return std::move(*reply);
}

Outcome<double> LibreVna::number(std::string const &text) {
  auto const reply = query(text);
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const value = parse_number(*reply);
  if(!value.has_value()) {
    return fail(RFBENCH_ERROR_DEVICE, "LibreVNA-GUI answers '" + *reply + "' to " + text + ", which is no number");
  }
  return *value;
}

Result LibreVna::read_spectrum() {
  for(auto const &[text, target] :
      {std::pair{"SA:FREQ:CENT?", &center_hz}, std::pair{"SA:FREQ:SPAN?", &span_hz}, std::pair{"SA:ACQ:RBW?", &resolution_hz}}) {
    auto const value = number(text);
    if(!value.has_value()) {
      return std::unexpected{value.error()};
    }
    *target = *value;
  }
  auto const name = query("SA:ACQ:DET?");
  if(!name.has_value()) {
    return std::unexpected{name.error()};
  }
  auto const found = std::ranges::find(detectors, *name, &std::pair<std::string_view, RfbenchDetector>::first);
  if(found == detectors.end()) {
    return fail(RFBENCH_ERROR_DEVICE, "LibreVNA-GUI has the detector '" + *name + "', which the driver does not know");
  }
  detector = found->second;
  return {};
}

Result LibreVna::enter(Mode next) {
  if(next == mode) {
    return {};
  }
  if(auto const off = outputs_off(); !off.has_value()) {
    return off;
  }
  if(auto const sent = command(next == Mode::spectrum ? "DEV:MODE SA" : "DEV:MODE GEN"); !sent.has_value()) {
    return sent;
  }
  mode = next;
  ++generation;
  sweep_start_ns.reset();
  ready.reset();
  if(host != nullptr && host->event != nullptr) {
    host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, next == Mode::spectrum ? RFBENCH_SPECTRUM_V1 : RFBENCH_SIGNAL_SOURCE_V1, 0,
                next == Mode::spectrum ? "spectrum analyzer" : "generator");
  }
  return {};
}

Result LibreVna::identity(RfbenchIdentity &identity) const {
  identity.vendor = "LibreVNA";
  identity.model = "LibreVNA";
  identity.serial = serial.c_str();
  identity.firmware = firmware.c_str();
  identity.options = hardware.c_str();
  identity.capabilities = capabilities.data();
  identity.active_capabilities = mode == Mode::spectrum ? spectrum_mode.data() : generator_mode.data();
  return {};
}

Result LibreVna::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
  struct Instance {
    char const *id;
    char const *name;
    Mode mode;
  };
  constexpr std::array<Instance, 2> instances{
      {{RFBENCH_SPECTRUM_V1, "analyzer", Mode::spectrum}, {RFBENCH_SIGNAL_SOURCE_V1, "port1", Mode::generator}}};
  if(index >= instances.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the LibreVNA has " + std::to_string(instances.size()) + " capability instances");
  }
  info.index = 0;
  info.id = instances[index].id;
  info.name = instances[index].name;
  info.flags = mode == instances[index].mode ? RFBENCH_CAPABILITY_ACTIVE : 0U;
  return {};
}

RfbenchCapability LibreVna::capability_ops(std::uint32_t index) noexcept {
  switch(index) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::spectrum_v1<LibreVna>};
  case 1:
    return {.self = this, .ops = &rfbench::driver::signal_source_v1<LibreVna>};
  default:
    return {};
  }
}

Result LibreVna::outputs_off() {
  for(char const *text : {"GEN:PORT 0", "SA:TRACK:EN FALSE"}) {
    if(auto const sent = command(text); !sent.has_value()) {
      return sent;
    }
  }
  output_on = false;
  return {};
}

Result LibreVna::limits(RfbenchSpectrumLimits &limits) const {
  limits.fields = spectrum_fields;
  limits.frequency_hz = frequency_hz;
  limits.span_hz = {.min = 1e3, .max = frequency_hz.max - frequency_hz.min};
  limits.points = {.min = sweep_points, .max = sweep_points};
  limits.rbw_hz = rbw_hz;
  for(auto const &[name, value] : detectors) {
    limits.detectors |= 1U << value;
  }
  limits.trace_modes = 1U << RFBENCH_TRACE_CLEAR_WRITE;
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL; // free-running sweep; its only source is its own input
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL;
  limits.unit = RFBENCH_UNIT_DBM;
  return {};
}

void LibreVna::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = spectrum_fields | RFBENCH_SPECTRUM_POINTS;
  applied.center_hz = center_hz;
  applied.span_hz = span_hz;
  applied.points = sweep_points;
  applied.rbw_hz = resolution_hz;
  applied.rbw_auto = false;
  applied.detector = detector;
  applied.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  applied.settings_generation = generation;
}

Result LibreVna::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  report(applied);
  if(requested.fields == 0) {
    if(mode != Mode::spectrum) {
      return fail(RFBENCH_ERROR_WRONG_MODE, "the LibreVNA is a generator now");
    }
    return {};
  }
  if(std::uint64_t const unknown = requested.fields & ~spectrum_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the LibreVNA's spectrum analyzer does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  // the comparisons are written so that NaN fails them
  if(has(RFBENCH_SPECTRUM_FREQUENCY) && !(requested.span_hz >= 1e3 && requested.center_hz - requested.span_hz / 2 >= frequency_hz.min &&
                                          requested.center_hz + requested.span_hz / 2 <= frequency_hz.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the frequency range must lie within {:g} to {:g} Hz, with a span of at least 1 kHz", frequency_hz.min, frequency_hz.max),
                RFBENCH_SPECTRUM_FREQUENCY);
  }
  if(has(RFBENCH_SPECTRUM_RBW) && (requested.rbw_auto || !(rbw_hz.min <= requested.rbw_hz && requested.rbw_hz <= rbw_hz.max))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the RBW is {:g} to {:g} Hz and has no automatic setting", rbw_hz.min, rbw_hz.max),
                RFBENCH_SPECTRUM_RBW);
  }
  auto const name = std::ranges::find(detectors, requested.detector, &std::pair<std::string_view, RfbenchDetector>::second);
  if(has(RFBENCH_SPECTRUM_DETECTOR) && name == detectors.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is peak, negative peak, normal, sample or average", RFBENCH_SPECTRUM_DETECTOR);
  }
  Result result = enter(Mode::spectrum);
  std::vector<std::string> commands;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    // the GUI keeps its range within the device's, so the center is sent again after a span that moved it
    commands.push_back(fmt::format("SA:FREQ:CENT {:.0f}", requested.center_hz));
    commands.push_back(fmt::format("SA:FREQ:SPAN {:.0f}", requested.span_hz));
    commands.push_back(fmt::format("SA:FREQ:CENT {:.0f}", requested.center_hz));
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    commands.push_back(fmt::format("SA:ACQ:RBW {:.0f}", requested.rbw_hz));
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    commands.push_back("SA:ACQ:DET " + std::string{name->first});
  }
  for(std::string const &text : commands) {
    if(!result.has_value()) {
      break;
    }
    result = command(text);
  }
  ++generation; // a sent setting restarts the GUI's sweep
  sweep_start_ns.reset();
  ready.reset();
  if(auto const read = read_spectrum(); result.has_value() && !read.has_value()) {
    result = read;
  }
  report(applied);
  return result;
}

Result LibreVna::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  report(applied);
  if(mode != Mode::spectrum) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the LibreVNA is a generator now");
  }
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(!ready.has_value()) {
    if(!sweep_start_ns.has_value()) {
      if(auto const sent = command("SA:ACQ:RUN"); !sent.has_value()) {
        return sent;
      }
      sweep_start_ns = now_ns();
    }
    auto const done =
        scpi.poll("SA:ACQ:FIN?", "TRUE", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::nanoseconds{timeout_ns}), poll_interval);
    if(!done.has_value()) {
      return from_transport(done.error());
    }
    std::int64_t const end_ns = now_ns();
    auto const data = query("SA:TRAC:DATA? PORT1");
    if(!data.has_value()) {
      return std::unexpected{data.error()};
    }
    // the trace is [<frequency>,<level in dBm>],... with equally spaced frequencies
    Ready read{.levels = {}, .start_hz = nan, .stop_hz = nan, .start_ns = *sweep_start_ns, .end_ns = end_ns};
    sweep_start_ns.reset();
    for(std::string_view rest = *data; !rest.empty();) {
      auto const close = rest.find(']');
      auto const comma = rest.find(',');
      if(!rest.starts_with('[') || close == std::string_view::npos || comma > close) {
        return fail(RFBENCH_ERROR_DEVICE, "LibreVNA-GUI's trace is not a list of [frequency,level]");
      }
      auto const frequency = parse_number(rest.substr(1, comma - 1));
      auto const level = parse_number(rest.substr(comma + 1, close - comma - 1));
      if(!frequency.has_value() || !level.has_value()) {
        return fail(RFBENCH_ERROR_DEVICE, "LibreVNA-GUI's trace has a point that is no pair of numbers");
      }
      read.start_hz = std::isnan(read.start_hz) ? *frequency : read.start_hz;
      read.stop_hz = *frequency;
      read.levels.push_back(static_cast<float>(*level));
      rest.remove_prefix(std::min(close + 2, rest.size())); // the bracket and the comma after it
    }
    if(read.levels.size() < 2) {
      return fail(RFBENCH_ERROR_DEVICE, "LibreVNA-GUI's trace has fewer than 2 points");
    }
    ready = std::move(read);
  }
  trace.points = static_cast<std::uint32_t>(ready->levels.size());
  if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < trace.points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has " + std::to_string(trace.points) + " points");
  }
  std::ranges::copy(ready->levels, rfbench::driver::buffer_channel<float>(trace.levels, 0));
  trace.levels.channels = 1; // the LibreVNA has no negative peaks
  trace.start_hz = ready->start_hz;
  trace.stop_hz = ready->stop_hz;
  trace.start = {.ns = ready->start_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.end = {.ns = ready->end_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.flags = 0;
  trace.level_accuracy_db = nan;
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  trace.settings_generation = generation;
  ready.reset();
  return {};
}

Result LibreVna::limits(RfbenchSignalSourceLimits &limits) const {
  limits.fields = source_fields;
  limits.frequency_hz = frequency_hz;
  limits.level_dbm = level_dbm;
  return {};
}

void LibreVna::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = source_fields;
  applied.frequency_hz = source_frequency_hz;
  applied.level_dbm = source_level_dbm;
  applied.output_on = output_on;
  applied.settings_generation = generation;
}

Result LibreVna::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  Call const call{gate};
  report(applied);
  if(requested.fields == 0) {
    if(mode != Mode::generator) {
      return fail(RFBENCH_ERROR_WRONG_MODE, "the LibreVNA is a spectrum analyzer now");
    }
    return {};
  }
  if(std::uint64_t const unknown = requested.fields & ~source_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the LibreVNA's generator does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSignalSourceField field) { return (requested.fields & field) != 0; };
  // the comparisons are written so that NaN fails them; the GUI would clamp a value outside the limits instead of refusing it
  if(has(RFBENCH_SOURCE_FREQUENCY) && !(frequency_hz.min < requested.frequency_hz && requested.frequency_hz <= frequency_hz.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the frequency must be above {:g} and up to {:g} Hz", frequency_hz.min, frequency_hz.max),
                RFBENCH_SOURCE_FREQUENCY);
  }
  if(has(RFBENCH_SOURCE_LEVEL) && !(level_dbm.min <= requested.level_dbm && requested.level_dbm <= level_dbm.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the level must be {:g} to {:g} dBm", level_dbm.min, level_dbm.max),
                RFBENCH_SOURCE_LEVEL);
  }
  bool const switch_on = has(RFBENCH_SOURCE_OUTPUT) && requested.output_on;
  Result result = enter(Mode::generator);
  if(result.has_value() && has(RFBENCH_SOURCE_OUTPUT) && !requested.output_on) {
    result = outputs_off();
  }
  // GEN:FREQ? answers with 6 significant digits, so the frequency sent is the one reported
  if(result.has_value() && has(RFBENCH_SOURCE_FREQUENCY)) {
    result = command(fmt::format("GEN:FREQ {:.0f}", requested.frequency_hz));
    source_frequency_hz = result.has_value() ? std::round(requested.frequency_hz) : nan;
  }
  if(result.has_value() && has(RFBENCH_SOURCE_LEVEL)) {
    result = command(fmt::format("GEN:LVL {:.2f}", requested.level_dbm));
    source_level_dbm = result.has_value() ? std::round(requested.level_dbm * 100.0) / 100.0 : nan;
  }
  if(result.has_value() && switch_on) {
    result = command("GEN:PORT 1");
    output_on = result.has_value();
  }
  if(!result.has_value() && output_on) {
    std::ignore = outputs_off(); // the request failed, so its output stays off
  }
  if(result.has_value()) {
    ++generation; // a generator that may have taken a command reports a new generation
  }
  report(applied);
  return result;
}

/**
 * Cuts an address at a character.
 *
 * @param text the address
 * @param separator the character
 *
 * @return the part before it, and the part after it when it is there
 */
[[nodiscard]] std::pair<std::string_view, std::optional<std::string_view>> split_at(std::string_view text, char separator) {
  auto const at = text.find(separator);
  if(at == std::string_view::npos) {
    return {text, std::nullopt};
  }
  return {text.substr(0, at), text.substr(at + 1)};
}

/**
 * Opens the instrument at an address.
 *
 * @param host the engine's services
 * @param address "librevna:<serial>[?record=<file>]" or "librevna:replay=<file>"
 *
 * @return the instrument, or why it cannot be opened
 */
[[nodiscard]] Outcome<std::unique_ptr<LibreVna>> open_address(RfbenchHost const *host, std::string_view address) {
  address.remove_prefix(std::min(address.find(':') + 1, address.size()));
  if(address.starts_with("replay=")) {
    auto stream = transport::replay(std::string{address.substr(7)});
    if(!stream.has_value()) {
      return from_transport(stream.error());
    }
    return LibreVna::make(std::move(*stream), nullptr, host, "");
  }
  auto const [serial, query] = split_at(address, '?');
  if(query.has_value() && !query->starts_with("record=")) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the only option of the address is ?record=<file>");
  }
  auto const devices = transport::list_usb_devices();
  if(std::ranges::none_of(devices, [&](transport::UsbDevice const &device) {
       return device.vendor_id == usb_vendor_id && device.product_id == usb_product_id && device.serial == serial;
     })) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "no LibreVNA with the serial number '" + std::string{serial} + "' (USB 1209:4121) is attached");
  }
  auto gui = std::make_unique<Gui>();
  auto stream = start_gui(*gui, std::string{serial});
  if(!stream.has_value()) {
    return std::unexpected{stream.error()};
  }
  if(query.has_value()) {
    auto recorder = transport::record(std::move(*stream), std::string{query->substr(7)});
    if(!recorder.has_value()) {
      return from_transport(recorder.error());
    }
    *stream = std::move(*recorder);
  }
  return LibreVna::make(std::move(*stream), std::move(gui), host, std::string{serial});
}

RfbenchStatus discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    if(!find_gui().has_value()) {
      return {}; // without LibreVNA-GUI no device can be opened
    }
    for(transport::UsbDevice const &device : transport::list_usb_devices()) {
      if(device.vendor_id != usb_vendor_id || device.product_id != usb_product_id || device.serial.empty()) {
        continue;
      }
      std::string const address = "librevna:" + device.serial;
      std::string const label = "LibreVNA " + device.serial;
      RfbenchDeviceInfo const info{.struct_size = sizeof(RfbenchDeviceInfo),
                                   .reserved0 = 0,
                                   .address = address.c_str(),
                                   .vendor = "LibreVNA",
                                   .model = "LibreVNA",
                                   .serial = device.serial.c_str(),
                                   .label = label.c_str()};
      found(context, &info);
    }
    return {};
  });
}

RfbenchStatus open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    auto opened = open_address(host, address);
    if(!opened.has_value()) {
      return std::unexpected{opened.error()};
    }
    instrument->self = opened->release();
    instrument->ops = &rfbench::driver::instrument_ops<LibreVna>;
    return {};
  });
}

constexpr RfbenchDriver driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "librevna", .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "librevna",
                               .version = "0.0.1",
                               .drivers = drivers.data(),
                               .driver_count = static_cast<std::uint32_t>(drivers.size()),
                               .reserved0 = 0,
                               .shutdown = nullptr};

} // namespace

RFBENCH_PLUGIN_DEFINE_ENTRY {
  RFBENCH_PLUGIN_CHECK_HOST(host);
  return &plugin;
}
