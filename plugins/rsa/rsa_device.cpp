// The Tektronix RSA507A plugin of doc/plugins/rsa.md: the vendor library's calls (through Api) wrapped into the Device model. The library
// has one global connection, so one process-wide claim guards it (§2d); a close never waits for the slow disconnect (§2d).

#include "rsa_device.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

#include "rfbench/device/plugin.hpp"

namespace rfbench::plugins::rsa {
namespace {

using namespace rfbench::device;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;
using wall_time = std::chrono::system_clock::time_point;
namespace v = vendor;

constexpr auto claim_slice = 50ms;     // the longest real-time wait without a stop check (§2d step 1)
constexpr auto claim_deadline = 30s;   // the wait for a previous disconnect (§2d step 1)
constexpr auto connect_busy = 10s;     // the busy window announced for a connect (§2d step 4)
constexpr int acquire_slice_ms = 40;   // SPECTRUM_WaitForTraceReady's timeout (§2f step 4)
constexpr auto acquire_timeout = 10min;
constexpr auto report_every = 250ms;
constexpr auto status_every = 10s;
constexpr double busy_margin_s = 2.0;  // a wait expected to last longer announces busy (§2f)
constexpr std::uint16_t acq_status_mask = 0x33;

#define RSA_TRY(expr)                                                                                                                                \
  do {                                                                                                                                               \
    if (auto rsa_try_ = (expr); !rsa_try_) {                                                                                                         \
      return std::unexpected{std::move(rsa_try_.error())};                                                                                           \
    }                                                                                                                                                \
  } while (false)

// ---- the process-wide claim (§2d) ----

enum class Phase { connecting, connected, disconnecting };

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
  Claim &c = claim();
  {
    std::scoped_lock const lock{c.mutex};
    c.serial.reset();
  }
  c.cv.notify_all();
}

void set_phase(Phase phase) {
  std::scoped_lock const lock{claim().mutex};
  claim().phase = phase;
}

// ---- vendor statuses (§2g) ----

enum class Kind { disconnected, unsupported, timeout, transfer, rejecting, unavailable, other };

Kind classify(int status) {
  switch (status) {
  case v::errorNotConnected:
  case 3101:
  case 3102:
  case 3103:
  case 3104:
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
    return Kind::unavailable;
  default:
    return Kind::other;
  }
}

// A status that ends a write with an Error instead of rejecting entries (§2e step 4).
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

Error status_error(Api const &api, std::string_view function, int status, Id id = {}) {
  return Error{code_of(classify(status)), status_text(api, function, status), std::move(id)};
}

// ---- parameter tables ----

struct Named {
  char const *id;
  char const *label;
  int value;
};

constexpr std::array<Named, 6> windows = {{{"kaiser", "Kaiser", v::SpectrumWindow_Kaiser},
                                           {"mil_6db", "MIL 6 dB", v::SpectrumWindow_Mil6dB},
                                           {"blackman_harris", "Blackman-Harris", v::SpectrumWindow_BlackmanHarris},
                                           {"rectangle", "Rectangle", v::SpectrumWindow_Rectangle},
                                           {"flat_top", "Flat top", v::SpectrumWindow_FlatTop},
                                           {"hann", "Hann", v::SpectrumWindow_Hann}}};
constexpr std::array<Named, 4> detectors = {{{"peak", "Positive peak", v::SpectrumDetector_PosPeak},
                                             {"neg_peak", "Negative peak", v::SpectrumDetector_NegPeak},
                                             {"rms", "RMS (average of voltage)", v::SpectrumDetector_AverageVRMS},
                                             {"sample", "Sample", v::SpectrumDetector_Sample}}};

template <std::size_t N> Named const *find_named(std::array<Named, N> const &table, std::string_view id) {
  for (Named const &named : table) {
    if (id == named.id) {
      return &named;
    }
  }
  return nullptr;
}

template <std::size_t N> std::string name_of(std::array<Named, N> const &table, int value) {
  for (Named const &named : table) {
    if (named.value == value) {
      return named.id;
    }
  }
  return {};
}

std::optional<double> real_of(Value const &value) {
  if (auto const *d = std::get_if<double>(&value)) {
    return *d;
  }
  return std::nullopt;
}

bool in_range(double x, double low, double high) {
  return x >= low && x <= high; // false for NaN
}

bool values_equal(Value const &a, Value const &b) {
  if (a.index() != b.index()) {
    return false;
  }
  if (auto const *x = std::get_if<double>(&a)) {
    return *x == std::get<double>(b);
  }
  if (auto const *x = std::get_if<bool>(&a)) {
    return *x == std::get<bool>(b);
  }
  if (auto const *x = std::get_if<std::int64_t>(&a)) {
    return *x == std::get<std::int64_t>(b);
  }
  if (auto const *x = std::get_if<std::string>(&a)) {
    return *x == std::get<std::string>(b);
  }
  return true; // monostate
}

// §2e step 5: frequencies agree within 1e-9 relative, other reals within 1e-6 relative, absolute 1e-9.
bool same_as_requested(Id const &id, Value const &requested, Value const &actual) {
  auto const x = real_of(requested);
  auto const y = real_of(actual);
  if (!x || !y) {
    return values_equal(requested, actual);
  }
  bool const frequency = id.starts_with("sweep.") || id == "rbw";
  double const relative = frequency ? 1e-9 : 1e-6;
  return std::abs(*x - *y) <= relative * std::max(std::abs(*x), std::abs(*y)) + 1e-9;
}

std::string_view text_of(char const (&field)[v::DEVINFO_MAX_STRLEN]) {
  return std::string_view{field, strnlen(field, v::DEVINFO_MAX_STRLEN)};
}

// What a write is made of: one vendor call (or none) with the request entries it settles.
enum class OpKind { center, settings, reference, auto_attenuation, attenuation, preamp, detector, generator_on, generator_off, generator_level, keep_level, no_call };

struct Op {
  OpKind kind = OpKind::no_call;
  double number = 0;
  bool flag = false;
  std::vector<std::size_t> entries; // indices into the request
};

bool has_call(OpKind kind) {
  return kind != OpKind::keep_level && kind != OpKind::no_call;
}

// Groups of Gets, in the order of the read-back list (§2e).
enum Group : unsigned {
  g_center = 1u << 0,
  g_settings = 1u << 1,
  g_reference = 1u << 2,
  g_auto = 1u << 3,
  g_attenuation = 1u << 4,
  g_preamp = 1u << 5,
  g_detector = 1u << 6,
  g_generator = 1u << 7,
  g_over_temperature = 1u << 8,
  g_warmup = 1u << 9,
  g_alignment = 1u << 10,
  g_gnss = 1u << 11,
};
constexpr unsigned write_groups = 0xFF;
constexpr unsigned all_groups = 0xFFF;
constexpr unsigned status_groups = g_over_temperature | g_warmup | g_alignment;

unsigned groups_of(std::string_view id) {
  static std::map<std::string_view, unsigned> const table = {
      {"sweep.center", g_center},
      {"sweep.start", g_settings},
      {"sweep.stop", g_settings},
      {"sweep.span", g_settings},
      {"sweep.points", g_settings},
      {"rbw", g_settings},
      {"window", g_settings},
      {"ref_level", g_reference},
      {"attenuation.auto", g_auto},
      {"attenuation", g_attenuation},
      {"preamp", g_preamp},
      {"detector", g_detector},
      {"generator.output", g_generator},
      {"generator.level", g_generator},
      {"status.over_temperature", g_over_temperature},
      {"status.warmed_up", g_warmup},
      {"status.alignment_needed", g_alignment},
      {"gnss.antenna_power", g_gnss},
  };
  auto const found = table.find(id);
  return found == table.end() ? 0u : found->second;
}

// The last read-back of everything the library reports.
struct State {
  double center = 0;
  v::Spectrum_Settings settings{};
  double reference_dbm = 0;
  bool auto_attenuation = false;
  double attenuation_db = 0; // positive; the library's value is negative
  bool preamp = false;
  v::SpectrumDetectors detector = v::SpectrumDetector_PosPeak;
  bool generator_on = false;
  double generator_dbm = 0; // valid while generator_on
  bool over_temperature = false;
  bool warmed_up = false;
  bool alignment_needed = false;
  bool gnss_power = false;
};

struct Pending {
  steady_time t0;
  wall_time time_start;
  std::uint64_t settings_sequence = 0;
  double estimate_s = 0;
  Grid grid;
  Values provenance;
};

enum class Wait { ready, stopped };

class RsaDevice final : public Device {
public:
  RsaDevice(Api api, std::string serial, Host &host, Clock const &clock)
      : api_(api), serial_(std::move(serial)), host_(host), clock_(clock) {}
  ~RsaDevice() override;
  RsaDevice(RsaDevice const &) = delete;
  RsaDevice &operator=(RsaDevice const &) = delete;

  Result<void> initialize();

  Schema schema() override { return schema_; }
  Result<Values> read(std::span<const Id> ids, Progress &progress) override;
  Result<WriteReport> write(Values const &changes, Progress &progress) override;
  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override;
  Result<void> acquire(Sink &sink) override;

private:
  Result<void> check(std::string_view function, int status, Id const &id = {}) const;
  Result<void> refresh(unsigned groups);
  Value value_of(Id const &id) const;
  Values snapshot() const;
  Values provenance_now() const;
  Schema build_schema() const;
  Result<Wait> wait_ready(Progress &progress, bool acquiring);
  Result<Frame> take_trace();
  Result<void> finish_pending(Progress &progress);
  Result<void> poll_status(Sink &sink);

  Api api_;
  std::string serial_;
  Host &host_;
  Clock const &clock_;

  v::DEVICE_INFO info_{};
  Schema schema_;
  v::Spectrum_Limits limits_{};
  double min_center_ = 0;
  double max_center_ = 0;
  bool generator_installed_ = false;
  bool gnss_installed_ = false;

  State s_;
  std::optional<double> generator_copy_; // the level the library cannot report while the output is off
  double display_range_db_ = 100;        // the plugin-side display range; the library has none (§4)
  bool continuous_ = true;
  bool armed_ = false;
  bool spectrum_enabled_ = false;
  bool running_ = false;
  bool busy_set_ = false;
  bool low_supply_logged_ = false;
  std::uint64_t settings_sequence_ = 1;

  std::optional<Pending> pending_;
  std::optional<Frame> held_;
  std::optional<std::chrono::steady_clock::duration> last_duration_;
  std::uint64_t last_duration_sequence_ = 0;
  steady_time last_poll_{};
};

// The destructor makes no vendor call: the claim goes to "disconnecting" and a detached thread stops the device, switches the generator
// off and disconnects, so close returns at once (§2d).
RsaDevice::~RsaDevice() {
  set_phase(Phase::disconnecting);
  auto close_sequence = [api = api_, running = running_, generator = generator_installed_] {
    if (running) {
      api.DEVICE_Stop();
    }
    if (generator) {
      api.TRKGEN_SetEnable(false);
    }
    api.DEVICE_Disconnect();
    release_claim();
  };
  // A thread that cannot start leaves the claim stuck, so the sequence then runs here.
  try {
    std::thread(close_sequence).detach();
  } catch (std::system_error const &) {
    close_sequence();
  }
}

Result<void> RsaDevice::check(std::string_view function, int status, Id const &id) const {
  if (status == v::noError) {
    return {};
  }
  return std::unexpected{status_error(api_, function, status, id)};
}

// Calls the Gets of the groups in the order of the read-back list (§2e). An unavailable status of a GNSS Get reads as "not on".
Result<void> RsaDevice::refresh(unsigned groups) {
  if (groups & g_center) {
    RSA_TRY(check("CONFIG_GetCenterFreq", api_.CONFIG_GetCenterFreq(&s_.center), "sweep.center"));
  }
  if (groups & g_settings) {
    RSA_TRY(check("SPECTRUM_GetSettings", api_.SPECTRUM_GetSettings(&s_.settings)));
  }
  if (groups & g_reference) {
    RSA_TRY(check("CONFIG_GetReferenceLevel", api_.CONFIG_GetReferenceLevel(&s_.reference_dbm), "ref_level"));
  }
  if (groups & g_auto) {
    RSA_TRY(check("CONFIG_GetAutoAttenuationEnable", api_.CONFIG_GetAutoAttenuationEnable(&s_.auto_attenuation), "attenuation.auto"));
  }
  if (groups & g_attenuation) {
    double negative = 0;
    RSA_TRY(check("CONFIG_GetRFAttenuator", api_.CONFIG_GetRFAttenuator(&negative), "attenuation"));
    s_.attenuation_db = std::round(-negative);
  }
  if (groups & g_preamp) {
    RSA_TRY(check("CONFIG_GetRFPreampEnable", api_.CONFIG_GetRFPreampEnable(&s_.preamp), "preamp"));
  }
  if (groups & g_detector) {
    bool enabled = false;
    v::SpectrumDetectors detector = v::SpectrumDetector_PosPeak;
    RSA_TRY(check("SPECTRUM_GetTraceType", api_.SPECTRUM_GetTraceType(v::SpectrumTrace1, &enabled, &detector), "detector"));
    s_.detector = detector;
  }
  if ((groups & g_generator) && generator_installed_) {
    RSA_TRY(check("TRKGEN_GetEnable", api_.TRKGEN_GetEnable(&s_.generator_on), "generator.output"));
    if (s_.generator_on) {
      RSA_TRY(check("TRKGEN_GetOutputLevel", api_.TRKGEN_GetOutputLevel(&s_.generator_dbm), "generator.level"));
      generator_copy_ = s_.generator_dbm;
    }
  }
  if (groups & g_over_temperature) {
    RSA_TRY(check("DEVICE_GetOverTemperatureStatus", api_.DEVICE_GetOverTemperatureStatus(&s_.over_temperature), "status.over_temperature"));
  }
  if (groups & g_warmup) {
    RSA_TRY(check("ALIGN_GetWarmupStatus", api_.ALIGN_GetWarmupStatus(&s_.warmed_up), "status.warmed_up"));
  }
  if (groups & g_alignment) {
    RSA_TRY(check("ALIGN_GetAlignmentNeeded", api_.ALIGN_GetAlignmentNeeded(&s_.alignment_needed), "status.alignment_needed"));
  }
  if ((groups & g_gnss) && gnss_installed_) {
    int const status = api_.GNSS_GetAntennaPower(&s_.gnss_power);
    if (classify(status) == Kind::unavailable) {
      s_.gnss_power = false;
    } else {
      RSA_TRY(check("GNSS_GetAntennaPower", status, "gnss.antenna_power"));
    }
  }
  return {};
}

Value RsaDevice::value_of(Id const &id) const {
  v::Spectrum_Settings const &set = s_.settings;
  if (id == "mode") {
    return Value{std::string{"analyzer"}};
  }
  if (id == "sweep.center") {
    return Value{s_.center};
  }
  if (id == "sweep.start") {
    return Value{set.actualStartFreq};
  }
  if (id == "sweep.stop") {
    return Value{set.actualStopFreq};
  }
  if (id == "sweep.span") {
    return Value{set.actualStopFreq - set.actualStartFreq};
  }
  if (id == "sweep.points") {
    return Value{static_cast<std::int64_t>(set.traceLength)};
  }
  if (id == "rbw") {
    return Value{set.actualRBW};
  }
  if (id == "window") {
    return Value{name_of(windows, set.window)};
  }
  if (id == "ref_level") {
    return Value{s_.reference_dbm};
  }
  if (id == "display.range") {
    return Value{display_range_db_};
  }
  if (id == "attenuation.auto") {
    return Value{s_.auto_attenuation};
  }
  if (id == "attenuation") {
    return Value{s_.attenuation_db};
  }
  if (id == "preamp") {
    return Value{s_.preamp};
  }
  if (id == "detector") {
    return Value{name_of(detectors, s_.detector)};
  }
  if (id == "generator.output") {
    return Value{s_.generator_on};
  }
  if (id == "generator.level") {
    return generator_copy_ ? Value{*generator_copy_} : Value{};
  }
  if (id == "continuous") {
    return Value{continuous_};
  }
  if (id == "info.model") {
    return Value{std::string{text_of(info_.nomenclature)}};
  }
  if (id == "info.serial") {
    return Value{std::string{text_of(info_.serialNum)}};
  }
  if (id == "info.firmware") {
    return Value{std::string{text_of(info_.fwVersion)}};
  }
  if (id == "info.fpga") {
    return Value{std::string{text_of(info_.fpgaVersion)}};
  }
  if (id == "info.hardware") {
    return Value{std::string{text_of(info_.hwVersion)}};
  }
  if (id == "info.api_version") {
    return Value{std::string{text_of(info_.apiVersion)}};
  }
  if (id == "status.over_temperature") {
    return Value{s_.over_temperature};
  }
  if (id == "status.warmed_up") {
    return Value{s_.warmed_up};
  }
  if (id == "status.alignment_needed") {
    return Value{s_.alignment_needed};
  }
  if (id == "gnss.antenna_power") {
    return Value{s_.gnss_power};
  }
  return Value{};
}

Values RsaDevice::snapshot() const {
  Values out;
  for (Parameter const &p : schema_.parameters) {
    out.emplace_back(p.id, value_of(p.id));
  }
  return out;
}

Values RsaDevice::provenance_now() const {
  Values out;
  for (Parameter const &p : schema_.parameters) {
    if (p.shapes_data) {
      out.emplace_back(p.id, value_of(p.id));
    }
  }
  return out;
}

Schema RsaDevice::build_schema() const {
  Schema schema;
  schema.device_label = "Tektronix " + std::string{text_of(info_.nomenclature)} + " " + serial_ + " (firmware " +
                        std::string{text_of(info_.fwVersion)} + ")";
  double const max_span = limits_.maxSpan;
  double const edge_low = std::max(0.0, min_center_ - max_span / 2);
  double const edge_high = max_center_ + max_span / 2;

  auto make = [](Id id, std::string label, std::string description, Type type, Access access, std::string unit, bool shapes,
                 std::string tag) {
    Parameter p;
    p.id = std::move(id);
    p.label = std::move(label);
    p.description = std::move(description);
    p.type = type;
    p.access = access;
    p.unit = std::move(unit);
    p.shapes_data = shapes;
    p.tag = std::move(tag);
    return p;
  };
  auto &list = schema.parameters;

  auto mode = make("mode", "Mode", "the analyzer measures spectrum; IQ and DPX are not offered yet.", Type::choice, Access::read, "", true,
                   "device.mode");
  mode.choices = {Choice{"analyzer", "Spectrum analyzer", ""}};
  list.push_back(std::move(mode));

  auto center = make("sweep.center", "Center", "the middle of the sweep window.", Type::real, Access::read_write, "Hz", true, "spectrum.center");
  center.ranges = {Range{min_center_, max_center_, 0}};
  list.push_back(std::move(center));
  auto start = make("sweep.start", "Start", "the low edge of the sweep window; a write sets center and span.", Type::real,
                    Access::read_write, "Hz", true, "spectrum.start");
  start.ranges = {Range{edge_low, edge_high, 0}};
  list.push_back(std::move(start));
  auto stop = make("sweep.stop", "Stop", "the high edge of the sweep window; a write sets center and span.", Type::real,
                   Access::read_write, "Hz", true, "spectrum.stop");
  stop.ranges = {Range{edge_low, edge_high, 0}};
  list.push_back(std::move(stop));
  auto span = make("sweep.span", "Span", "the width of the sweep window.", Type::real, Access::read_write, "Hz", true, "spectrum.span");
  span.ranges = {Range{limits_.minSpan, limits_.maxSpan, 0}};
  list.push_back(std::move(span));
  auto points = make("sweep.points", "Points", "points per trace; the library accepts odd counts only.", Type::integer, Access::read_write,
                     "", true, "spectrum.points");
  points.ranges = {Range{static_cast<double>(limits_.minTraceLength), static_cast<double>(limits_.maxTraceLength), 0}};
  list.push_back(std::move(points));
  auto rbw = make("rbw", "RBW", "the resolution bandwidth of the window set below; the library rounds it.", Type::real, Access::read_write,
                  "Hz", true, "spectrum.rbw");
  rbw.ranges = {Range{limits_.minRBW, limits_.maxRBW, 0}};
  rbw.log_scale = true;
  list.push_back(std::move(rbw));
  auto window = make("window", "Window", "the FFT window; the RBW is that of this window.", Type::choice, Access::read_write, "", true, "");
  for (Named const &named : windows) {
    window.choices.push_back(Choice{named.id, named.label, ""});
  }
  list.push_back(std::move(window));
  auto reference = make("ref_level", "Reference level", "the top of the input range; alone it barely moves the noise floor.", Type::real,
                        Access::read_write, "dBm", true, "spectrum.ref_level");
  reference.ranges = {Range{-130, 30, 0}};
  list.push_back(std::move(reference));
  auto display_range = make("display.range", "Display range", "the level span from the reference level down.", Type::real,
                            Access::read_write, "dB", false, "spectrum.display_range");
  display_range.ranges = {Range{10, 200, 0}};
  list.push_back(std::move(display_range));
  list.push_back(make("attenuation.auto", "Auto attenuation", "the library picks the input attenuator from the reference level.",
                      Type::boolean, Access::read_write, "", true, ""));
  list.back().auto_of = "attenuation";
  auto attenuation = make("attenuation", "Attenuation", "the input attenuator in whole dB; it changes the noise floor by 1 to 2 dB.", Type::real,
                          Access::read_write, "dB", true, "spectrum.attenuation");
  attenuation.ranges = {Range{0, 51, 1}};
  list.push_back(std::move(attenuation));
  list.push_back(make("preamp", "Preamp", "the RF preamplifier; it lowers the noise floor by about 20 dB (not below a reference level of -50 dBm).",
                      Type::boolean, Access::read_write, "", true, "spectrum.preamp"));
  auto detector = make("detector", "Detector", "what trace 1 holds per point.", Type::choice, Access::read_write, "", true,
                       "spectrum.detector");
  for (Named const &named : detectors) {
    detector.choices.push_back(Choice{named.id, named.label, named.id});
  }
  list.push_back(std::move(detector));
  if (generator_installed_) {
    list.push_back(make("generator.output", "Output", "the tracking generator output; it is off after open and at close.",
                        Type::boolean, Access::read_write, "", true, "generator.output"));
    auto level = make("generator.level", "Level", "the output level, at most -3 dBm; the library clamps levels below -43 dBm.",
                       Type::real, Access::read_write, "dBm", true, "generator.level");
    level.ranges = {Range{std::numeric_limits<double>::lowest(), -3, 0}};
    list.push_back(std::move(level));
  }
  list.push_back(make("continuous", "Continuous", "false: the analyzer acquires only after a single sweep is armed.", Type::boolean,
                      Access::read_write, "", false, "spectrum.continuous"));
  for (auto const &[id, label] : std::array<std::pair<char const *, char const *>, 6>{{{"info.model", "Model"},
                                                                                       {"info.serial", "Serial number"},
                                                                                       {"info.firmware", "Firmware"},
                                                                                       {"info.fpga", "FPGA"},
                                                                                       {"info.hardware", "Hardware"},
                                                                                       {"info.api_version", "API version"}}}) {
    list.push_back(make(id, label, std::string{"the "} + label + " the analyzer reports at open.", Type::text, Access::read, "", false, ""));
  }
  list.push_back(make("status.over_temperature", "Over temperature", "the analyzer reports it is too hot; the library gives no degrees.",
                      Type::boolean, Access::read, "", false, ""));
  list.push_back(make("status.warmed_up", "Warmed up", "the analyzer has reached its operating temperature.", Type::boolean, Access::read, "", false, ""));
  list.push_back(make("status.alignment_needed", "Alignment needed", "the library asks for an alignment (always true after the preset).",
                      Type::boolean, Access::read, "", false, ""));
  if (gnss_installed_) {
    list.push_back(make("gnss.antenna_power", "GNSS antenna power", "the bias voltage at the GNSS antenna input; it is never switched on.",
                        Type::boolean, Access::read, "", false, ""));
  }

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one acquisition; with continuous on it does nothing.";
  single.cancellable = true;
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {"trace[1]"};
  schema.streams.push_back(std::move(spectrum));
  return schema;
}

// §2d steps 5 to 11, after the connect.
Result<void> RsaDevice::initialize() {
  RSA_TRY(check("DEVICE_GetInfo", api_.DEVICE_GetInfo(&info_)));
  if (text_of(info_.serialNum) != serial_) {
    return std::unexpected{Error{Code::device_error,
                                 "the analyzer reports the serial number " + std::string{text_of(info_.serialNum)} + ", not " + serial_, {}}};
  }
  // Outputs off, before anything else touches the device (§2d step 6).
  RSA_TRY(check("TRKGEN_GetHwInstalled", api_.TRKGEN_GetHwInstalled(&generator_installed_)));
  RSA_TRY(check("GNSS_GetHwInstalled", api_.GNSS_GetHwInstalled(&gnss_installed_)));
  if (generator_installed_) {
    RSA_TRY(check("TRKGEN_SetEnable", api_.TRKGEN_SetEnable(false)));
  }
  if (gnss_installed_) {
    if (int const status = api_.GNSS_SetAntennaPower(false); classify(status) != Kind::unavailable) {
      RSA_TRY(check("GNSS_SetAntennaPower", status));
    }
  }
  RSA_TRY(check("DEVICE_Stop", api_.DEVICE_Stop()));
  RSA_TRY(check("CONFIG_Preset", api_.CONFIG_Preset()));
  RSA_TRY(check("CONFIG_SetFrequencyReferenceSource", api_.CONFIG_SetFrequencyReferenceSource(v::FRS_INTERNAL)));
  // The outputs once more, read back (§2d step 8).
  if (generator_installed_) {
    RSA_TRY(check("TRKGEN_SetEnable", api_.TRKGEN_SetEnable(false)));
    bool on = false;
    RSA_TRY(check("TRKGEN_GetEnable", api_.TRKGEN_GetEnable(&on)));
    if (on) {
      return std::unexpected{Error{Code::device_error, "the tracking generator stays on", "generator.output"}};
    }
  }
  if (gnss_installed_) {
    bool on = false;
    if (int const status = api_.GNSS_GetAntennaPower(&on); classify(status) == Kind::unavailable) {
      on = false;
    } else {
      RSA_TRY(check("GNSS_GetAntennaPower", status));
    }
    if (on) {
      return std::unexpected{Error{Code::device_error, "the GNSS antenna power stays on", "gnss.antenna_power"}};
    }
  }
  RSA_TRY(check("CONFIG_GetMinCenterFreq", api_.CONFIG_GetMinCenterFreq(&min_center_)));
  RSA_TRY(check("CONFIG_GetMaxCenterFreq", api_.CONFIG_GetMaxCenterFreq(&max_center_)));
  RSA_TRY(check("SPECTRUM_GetLimits", api_.SPECTRUM_GetLimits(&limits_)));
  RSA_TRY(check("SPECTRUM_SetDefault", api_.SPECTRUM_SetDefault()));
  RSA_TRY(check("SPECTRUM_SetTraceType", api_.SPECTRUM_SetTraceType(v::SpectrumTrace1, true, v::SpectrumDetector_PosPeak)));
  RSA_TRY(check("SPECTRUM_SetTraceType", api_.SPECTRUM_SetTraceType(v::SpectrumTrace2, false, v::SpectrumDetector_NegPeak)));
  RSA_TRY(check("SPECTRUM_SetTraceType", api_.SPECTRUM_SetTraceType(v::SpectrumTrace3, false, v::SpectrumDetector_AverageVRMS)));
  v::Spectrum_Settings settings{};
  RSA_TRY(check("SPECTRUM_GetSettings", api_.SPECTRUM_GetSettings(&settings)));
  settings.verticalUnit = v::SpectrumVerticalUnit_dBm;
  RSA_TRY(check("SPECTRUM_SetSettings", api_.SPECTRUM_SetSettings(settings)));
  RSA_TRY(refresh(all_groups));
  schema_ = build_schema();
  last_poll_ = clock_.now();
  return {};
}

// ---- acquisition (§2f) ----

// Waits for the pending acquisition in slices of acquire_slice_ms. acquire reports progress and returns "stopped" on a stop request;
// read and run follow the busy rule and return Error{cancelled} on one.
Result<Wait> RsaDevice::wait_ready(Progress &progress, bool acquiring) {
  Pending const &p = *pending_;
  auto const entered = clock_.now();
  auto last_report = entered;
  auto const expected_end = p.t0 + std::chrono::duration_cast<steady_time::duration>(std::chrono::duration<double>(p.estimate_s));
  auto next_extension = std::max(expected_end, entered + std::chrono::duration_cast<steady_time::duration>(
                                                           std::chrono::duration<double>(busy_margin_s)));
  if (!acquiring && std::chrono::duration<double>(expected_end - entered).count() > busy_margin_s) {
    progress.busy_until(expected_end, "waiting for an acquisition");
    busy_set_ = true;
  }
  for (;;) {
    StopReason const reason = progress.stop_requested();
    if (acquiring) {
      if (reason == StopReason::close) {
        return std::unexpected{Error{Code::cancelled, "closed during an acquisition", {}}};
      }
      if (reason != StopReason::none) {
        return Wait::stopped;
      }
    } else if (reason != StopReason::none) {
      return std::unexpected{Error{Code::cancelled, "cancelled while waiting for an acquisition", {}}};
    }
    bool ready = false;
    RSA_TRY(check("SPECTRUM_WaitForTraceReady", api_.SPECTRUM_WaitForTraceReady(acquire_slice_ms, &ready)));
    auto const now = clock_.now();
    if (acquiring && now - last_report >= report_every) {
      progress.report(std::min(0.99, std::chrono::duration<double>(now - p.t0).count() / p.estimate_s), "acquiring");
      last_report = now;
    }
    if (ready) {
      return Wait::ready;
    }
    if (!acquiring && now >= next_extension) {
      next_extension = now + std::chrono::duration_cast<steady_time::duration>((now - p.t0) / 2);
      progress.busy_until(next_extension, "waiting for an acquisition");
      busy_set_ = true;
    }
    if (now - entered >= acquire_timeout) {
      return std::unexpected{Error{Code::timeout, "the acquisition did not finish within 10 minutes", {}}};
    }
  }
}

// Reads the trace of the ready acquisition into a frame and ends the pending state.
Result<Frame> RsaDevice::take_trace() {
  Pending const p = std::move(*pending_);
  pending_.reset();
  last_duration_ = clock_.now() - p.t0;
  last_duration_sequence_ = p.settings_sequence;
  auto const points = static_cast<int>(p.grid.count);
  std::vector<float> data(p.grid.count);
  int out = 0;
  RSA_TRY(check("SPECTRUM_GetTrace", api_.SPECTRUM_GetTrace(v::SpectrumTrace1, points, data.data(), &out)));
  if (out != points) {
    return std::unexpected{Error{Code::device_error,
                                 "RSA SPECTRUM_GetTrace returned " + std::to_string(out) + " points, not " + std::to_string(points), {}}};
  }
  v::Spectrum_TraceInfo trace_info{};
  RSA_TRY(check("SPECTRUM_GetTraceInfo", api_.SPECTRUM_GetTraceInfo(&trace_info)));
  auto const status = static_cast<std::uint16_t>(trace_info.acqDataStatus & acq_status_mask);
  if ((status & v::AcqDataStatus_LOW_SUPPLY_VOLTAGE) && !low_supply_logged_) {
    low_supply_logged_ = true;
    host_.log(Level::warning, "RSA reports a low supply voltage (power or USB)");
  }
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = p.settings_sequence;
  frame.time_start = p.time_start;
  frame.time = std::chrono::system_clock::now();
  frame.x = Axis{p.grid, "Hz"};
  frame.channels.push_back(Channel{"trace[1]", "dBm", std::move(data)});
  frame.provenance = p.provenance;
  frame.info.emplace_back("acq_status", Value{static_cast<std::int64_t>(status)});
  frame.complete = true;
  frame.gap = (status & v::AcqDataStatus_ADC_DATA_LOST) != 0;
  frame.overload = (status & v::AcqDataStatus_ADC_OVERRANGE) != 0;
  frame.uncalibrated = (status & v::AcqDataStatus_REF_OSC_UNLOCK) != 0;
  if (!continuous_) {
    armed_ = false;
  }
  return frame;
}

// Finishes a pending acquisition for read and run: the frame is held for the next acquire (§2f busy rule).
Result<void> RsaDevice::finish_pending(Progress &progress) {
  if (!pending_) {
    return {};
  }
  busy_set_ = false;
  auto const waited = wait_ready(progress, false);
  if (!waited) {
    return std::unexpected{waited.error()};
  }
  auto frame = take_trace();
  if (!frame) {
    return std::unexpected{frame.error()};
  }
  held_ = std::move(*frame);
  if (busy_set_) {
    progress.not_busy();
    busy_set_ = false;
  }
  return {};
}

Result<void> RsaDevice::poll_status(Sink &sink) {
  if (clock_.now() - last_poll_ < status_every) {
    return {};
  }
  Values before;
  for (char const *id : {"status.over_temperature", "status.warmed_up", "status.alignment_needed"}) {
    before.emplace_back(id, value_of(id));
  }
  RSA_TRY(refresh(status_groups));
  last_poll_ = clock_.now();
  Values changed;
  for (auto const &[id, old_value] : before) {
    if (Value now = value_of(id); !values_equal(old_value, now)) {
      changed.emplace_back(id, std::move(now));
    }
  }
  if (!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence_);
  }
  return {};
}

Result<void> RsaDevice::acquire(Sink &sink) {
  for (;;) {
    if (held_) {
      sink.frame(std::move(*held_));
      held_.reset();
    }
    if (!pending_) {
      if (sink.stop_requested() != StopReason::none) {
        return {};
      }
      if (!continuous_ && !armed_) {
        return poll_status(sink);
      }
    }
    if (!spectrum_enabled_) {
      RSA_TRY(check("SPECTRUM_SetEnable", api_.SPECTRUM_SetEnable(true)));
      spectrum_enabled_ = true;
    }
    if (!running_) {
      RSA_TRY(check("DEVICE_Run", api_.DEVICE_Run()));
      running_ = true;
    }
    if (!pending_) {
      Pending p;
      p.time_start = std::chrono::system_clock::now();
      p.t0 = clock_.now();
      RSA_TRY(check("SPECTRUM_AcquireTrace", api_.SPECTRUM_AcquireTrace()));
      double const span = s_.settings.actualStopFreq - s_.settings.actualStartFreq;
      p.estimate_s = last_duration_ && last_duration_sequence_ == settings_sequence_
                         ? std::chrono::duration<double>(*last_duration_).count() * 1.2
                         : 1.0 + 3.0 * span / 1e9; // §2f: a margin over the v1 measurements
      p.settings_sequence = settings_sequence_;
      p.grid = Grid{s_.settings.actualStartFreq, s_.settings.actualStopFreq, static_cast<std::uint32_t>(s_.settings.traceLength)};
      p.provenance = provenance_now();
      pending_ = std::move(p);
    }
    auto const waited = wait_ready(sink, true);
    if (!waited) {
      return std::unexpected{waited.error()};
    }
    if (*waited == Wait::stopped) {
      return {};
    }
    auto frame = take_trace();
    if (!frame) {
      return std::unexpected{frame.error()};
    }
    sink.frame(std::move(*frame));
  }
}

Result<Values> RsaDevice::run(Id const &action, Values const &, Progress &progress) {
  if (action != "single_sweep") {
    return std::unexpected{Error{Code::invalid_argument, "rsa: unknown action " + action, action}};
  }
  if (continuous_) {
    return Values{};
  }
  RSA_TRY(finish_pending(progress));
  armed_ = true;
  return Values{};
}

// ---- read ----

Result<Values> RsaDevice::read(std::span<const Id> ids, Progress &progress) {
  RSA_TRY(finish_pending(progress));
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if (wanted.empty()) {
    for (Parameter const &p : schema_.parameters) {
      wanted.push_back(p.id);
    }
  }
  unsigned groups = 0;
  for (Id const &id : wanted) {
    bool const known = std::ranges::any_of(schema_.parameters, [&](Parameter const &p) { return p.id == id; });
    if (!known) {
      return std::unexpected{Error{Code::invalid_argument, "rsa: not a readable parameter", id}};
    }
    groups |= groups_of(id);
  }
  RSA_TRY(refresh(groups));
  Values out;
  for (Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// ---- write (§2e) ----

Result<WriteReport> RsaDevice::write(Values const &changes, Progress &) {
  std::size_t const count = changes.size();
  std::vector<std::optional<std::string>> rejected(count);
  Values const before = snapshot();
  auto const generator_copy_before = generator_copy_;

  // Step 1: validate in order against the working values.
  v::Spectrum_Settings const &set = s_.settings;
  double work_start = set.actualStartFreq;
  double work_stop = set.actualStopFreq;
  double work_center = s_.center;
  double work_span = work_stop - work_start;
  double work_rbw = set.actualRBW;
  int work_points = set.traceLength;
  v::SpectrumWindows work_window = set.window;
  bool work_auto = s_.auto_attenuation;
  bool work_generator_on = s_.generator_on;
  std::optional<double> work_level = generator_copy_;
  double const edge_low = std::max(0.0, min_center_ - limits_.maxSpan / 2);
  double const edge_high = max_center_ + limits_.maxSpan / 2;

  std::vector<Op> ops;
  std::vector<std::size_t> sweep_entries;
  std::string sweep_problem;
  bool window_coerced = false; // an edge entry collapsed the window onto the written edge (§2e)
  Op *center_op = nullptr;
  Op *settings_op = nullptr;
  auto add_to = [&](Op *&slot, OpKind kind, std::size_t index) {
    if (slot == nullptr) {
      ops.push_back(Op{kind, 0, false, {}});
      slot = &ops.back();
    }
    slot->entries.push_back(index);
  };
  auto add_op = [&](OpKind kind, std::size_t index, double number, bool flag) {
    ops.push_back(Op{kind, number, flag, {index}});
  };
  ops.reserve(count + 2); // at most one op per entry plus the shared center and settings ops, so the slot pointers stay valid
  double const first_center = s_.center;
  double const first_span = work_span;

  for (std::size_t i = 0; i < count; ++i) {
    Id const &id = changes[i].first;
    Value const &value = changes[i].second;
    auto const number = real_of(value);
    auto const flag = std::get_if<bool>(&value);
    auto const text = std::get_if<std::string>(&value);
    auto const integer = std::get_if<std::int64_t>(&value);
    auto reject = [&](std::string message) { rejected[i] = std::move(message); };

    bool const known = std::ranges::any_of(schema_.parameters, [&](Parameter const &p) { return p.id == id; });
    if (!known) {
      reject("unknown parameter");
    } else if (id == "mode" || id.starts_with("info.") || id.starts_with("status.") || id == "gnss.antenna_power") {
      reject("read-only");
    } else if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span") {
      sweep_entries.push_back(i);
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
        sweep_problem = "a number is expected";
        continue;
      }
      if (id == "sweep.span" && *number < 0) { // a negative span has no edge to keep (device model §4.2)
        reject("the window must end above its start");
        sweep_problem = "the window must end above its start";
        continue;
      }
      double low = edge_low;
      double high = edge_high;
      if (id == "sweep.center") {
        low = min_center_;
        high = max_center_;
      } else if (id == "sweep.span") {
        low = limits_.minSpan;
        high = limits_.maxSpan;
      }
      double const wanted = std::clamp(*number, low, high); // device model §4.2: coerced to the nearest limit
      if (id == "sweep.start") {
        work_start = wanted;
        if (work_start > work_stop) { // the written edge wins; the other moves toward it, minSpan the smallest span (§2e)
          work_span = limits_.minSpan;
          work_stop = work_start + work_span;
          window_coerced = true;
        } else {
          work_span = work_stop - work_start;
          window_coerced = false; // a later edge entry that lands as written ends the collapse
        }
        work_center = (work_start + work_stop) / 2;
      } else if (id == "sweep.stop") {
        work_stop = wanted;
        if (work_stop < work_start) {
          work_span = limits_.minSpan;
          work_start = work_stop - work_span;
          window_coerced = true;
        } else {
          work_span = work_stop - work_start;
          window_coerced = false; // a later edge entry that lands as written ends the collapse
        }
        work_center = (work_start + work_stop) / 2;
      } else if (id == "sweep.center") {
        work_center = wanted;
        work_start = work_center - work_span / 2;
        work_stop = work_center + work_span / 2;
      } else {
        work_span = wanted;
        work_start = work_center - work_span / 2;
        work_stop = work_center + work_span / 2;
      }
    } else if (id == "sweep.points") {
      if (integer == nullptr) {
        reject("a whole number is expected");
      } else {
        // device model §4.2: coerced to the nearest limit; the library's status 1101 still decides oddness (§4).
        work_points = static_cast<int>(std::clamp<std::int64_t>(*integer, limits_.minTraceLength, limits_.maxTraceLength));
        add_to(settings_op, OpKind::settings, i);
      }
    } else if (id == "rbw") {
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
      } else {
        work_rbw = std::clamp(*number, limits_.minRBW, limits_.maxRBW); // device model §4.2
        add_to(settings_op, OpKind::settings, i);
      }
    } else if (id == "window") {
      Named const *named = text != nullptr ? find_named(windows, *text) : nullptr;
      if (named == nullptr) {
        reject("not one of the window choices");
      } else {
        work_window = static_cast<v::SpectrumWindows>(named->value);
        add_to(settings_op, OpKind::settings, i);
      }
    } else if (id == "ref_level") {
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
      } else {
        add_op(OpKind::reference, i, std::clamp(*number, -130.0, 30.0), false); // device model §4.2
      }
    } else if (id == "display.range") {
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
      } else {
        // device model §4.2: coerced to the nearest limit; the plugin keeps the value, the library has none (§4).
        add_op(OpKind::no_call, i, std::clamp(*number, 10.0, 200.0), false);
      }
    } else if (id == "attenuation.auto") {
      if (flag == nullptr) {
        reject("a boolean is expected");
      } else {
        work_auto = *flag;
        add_op(OpKind::auto_attenuation, i, 0, *flag);
      }
    } else if (id == "attenuation") {
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
      } else if (work_auto) {
        reject("switch off attenuation.auto first");
      } else {
        add_op(OpKind::attenuation, i, std::clamp(*number, 0.0, 51.0), false); // device model §4.2
      }
    } else if (id == "preamp") {
      if (flag == nullptr) {
        reject("a boolean is expected");
      } else {
        add_op(OpKind::preamp, i, 0, *flag);
      }
    } else if (id == "detector") {
      Named const *named = text != nullptr ? find_named(detectors, *text) : nullptr;
      if (named == nullptr) {
        reject("not one of the detector choices");
      } else {
        add_op(OpKind::detector, i, named->value, false);
      }
    } else if (id == "continuous") {
      if (flag == nullptr) {
        reject("a boolean is expected");
      } else {
        add_op(OpKind::no_call, i, 0, *flag);
      }
    } else if (id == "generator.level") {
      if (!number || !std::isfinite(*number)) {
        reject("a number is expected");
      } else {
        // device model §4.2: the safety limit stays a limit — a level above the maximum is coerced to it.
        double const level = std::min(*number, -3.0);
        work_level = level;
        add_op(work_generator_on ? OpKind::generator_level : OpKind::keep_level, i, level, false);
      }
    } else if (id == "generator.output") {
      if (flag == nullptr) {
        reject("a boolean is expected");
      } else if (*flag && !work_generator_on && !work_level) {
        reject("set generator.level first");
      } else if (*flag) {
        if (work_generator_on) {
          add_op(OpKind::no_call, i, 0, false); // already on: nothing to send
        } else {
          add_op(OpKind::generator_on, i, *work_level, true);
        }
        work_generator_on = true;
      } else {
        add_op(OpKind::generator_off, i, 0, false);
        work_generator_on = false;
      }
    }
    if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.center") {
      if (!rejected[i]) {
        add_to(center_op, OpKind::center, i);
      }
    }
    if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.span") {
      if (!rejected[i]) {
        add_to(settings_op, OpKind::settings, i);
      }
    }
  }
  if (!sweep_entries.empty() && sweep_problem.empty()) {
    if (!(work_start < work_stop)) {
      sweep_problem = "start must be below stop";
    } else if (!in_range(work_center, min_center_, max_center_)) {
      sweep_problem = "the center is outside the center frequency range";
    } else if (!in_range(work_span, limits_.minSpan, limits_.maxSpan)) {
      sweep_problem = "the span is outside the span range";
    }
  }
  if (!sweep_problem.empty()) {
    for (std::size_t i : sweep_entries) {
      rejected[i] = "sweep rejected: " + sweep_problem;
    }
    work_center = first_center;
    work_span = first_span;
    // No sweep call: drop the sweep entries from their ops; an op without entries is not sent.
    for (Op &op : ops) {
      std::erase_if(op.entries, [&](std::size_t i) { return rejected[i].has_value(); });
    }
  }

  bool const sweep_given = !sweep_entries.empty() && sweep_problem.empty();

  // The ops with entries left are sent.
  std::erase_if(ops, [](Op const &op) { return op.entries.empty(); });
  bool const needs_call = std::ranges::any_of(ops, [](Op const &op) { return has_call(op.kind); });

  // Step 2.
  if (needs_call && (pending_ || running_)) {
    RSA_TRY(check("DEVICE_Stop", api_.DEVICE_Stop()));
    running_ = false;
    pending_.reset();
  }

  // Step 3 and 4.
  bool generator_failed = false;
  for (Op &op : ops) {
    int status = v::noError;
    char const *function = "";
    switch (op.kind) {
    case OpKind::center:
      function = "CONFIG_SetCenterFreq";
      status = api_.CONFIG_SetCenterFreq(work_center);
      break;
    case OpKind::settings: {
      function = "SPECTRUM_SetSettings";
      v::Spectrum_Settings settings = s_.settings;
      if (sweep_given) {
        settings.span = work_span;
      }
      settings.rbw = work_rbw;
      settings.traceLength = work_points;
      settings.window = work_window;
      settings.verticalUnit = v::SpectrumVerticalUnit_dBm;
      status = api_.SPECTRUM_SetSettings(settings);
      break;
    }
    case OpKind::reference:
      function = "CONFIG_SetReferenceLevel";
      status = api_.CONFIG_SetReferenceLevel(op.number);
      break;
    case OpKind::auto_attenuation:
      function = "CONFIG_SetAutoAttenuationEnable";
      status = api_.CONFIG_SetAutoAttenuationEnable(op.flag);
      break;
    case OpKind::attenuation:
      function = "CONFIG_SetRFAttenuator";
      status = api_.CONFIG_SetRFAttenuator(-op.number);
      break;
    case OpKind::preamp:
      function = "CONFIG_SetRFPreampEnable";
      status = api_.CONFIG_SetRFPreampEnable(op.flag);
      break;
    case OpKind::detector:
      function = "SPECTRUM_SetTraceType";
      status = api_.SPECTRUM_SetTraceType(v::SpectrumTrace1, true, static_cast<v::SpectrumDetectors>(static_cast<int>(op.number)));
      break;
    case OpKind::generator_on:
      function = "TRKGEN_SetEnable";
      status = api_.TRKGEN_SetEnable(true);
      if (status == v::noError) {
        function = "TRKGEN_SetOutputLevel";
        status = api_.TRKGEN_SetOutputLevel(op.number);
        if (status != v::noError) {
          api_.TRKGEN_SetEnable(false); // the cleanup call is always made (§2e step 4)
        }
      }
      break;
    case OpKind::generator_off:
      function = "TRKGEN_SetEnable";
      status = api_.TRKGEN_SetEnable(false);
      break;
    case OpKind::generator_level:
      function = "TRKGEN_SetOutputLevel";
      status = api_.TRKGEN_SetOutputLevel(op.number);
      break;
    case OpKind::keep_level:
      generator_copy_ = op.number;
      break;
    case OpKind::no_call: {
      // The op is dispatched by its entry id: a generator.output entry while the output is on changes nothing (§4).
      std::string_view const entry = changes[op.entries.front()].first;
      if (entry == "continuous") {
        continuous_ = op.flag;
      } else if (entry == "display.range") {
        display_range_db_ = op.number; // the plugin-side display range (§4)
      }
      break;
    }
    }
    if (status == v::noError) {
      if (op.kind == OpKind::generator_level) {
        generator_copy_ = op.number;
      }
      continue;
    }
    Kind const kind = classify(status);
    Id const id = op.entries.size() == 1 ? changes[op.entries.front()].first : Id{};
    if (ends_write(kind)) {
      return std::unexpected{status_error(api_, function, status, id)};
    }
    std::string const message = status_text(api_, function, status);
    if (op.kind == OpKind::settings) {
      for (std::size_t i : op.entries) {
        Id const &entry = changes[i].first;
        bool const hit = status == v::errorParameterTraceLength ? entry == "sweep.points"
                         : status == v::errorSpanIsLessThanRBW  ? (entry == "sweep.span" || entry == "rbw")
                         : status == v::errorFrequencyOutOfRange ? (entry == "sweep.span" || entry == "sweep.start" || entry == "sweep.stop")
                                                                 : true;
        if (hit) {
          rejected[i] = message;
        }
      }
    } else {
      for (std::size_t i : op.entries) {
        rejected[i] = message;
      }
    }
    if (op.kind == OpKind::generator_on) {
      generator_failed = true;
    }
  }
  if (generator_failed) {
    for (std::size_t i = 0; i < count; ++i) {
      if (changes[i].first == "generator.level" || changes[i].first == "generator.output") {
        if (!rejected[i]) {
          rejected[i] = "the tracking generator could not be switched on";
        }
      }
    }
    generator_copy_ = generator_copy_before;
  }

  // Step 5; a write that made no call reads nothing back, so a pending acquisition sees no Get.
  if (needs_call) {
    RSA_TRY(refresh(write_groups));
  }
  WriteReport report;
  for (std::size_t i = 0; i < count; ++i) {
    auto const &[id, requested] = changes[i];
    WriteResult result;
    result.id = id;
    result.value = value_of(id);
    if (rejected[i]) {
      result.outcome = Outcome::rejected;
      result.message = *rejected[i];
    } else if (window_coerced && std::ranges::find(sweep_entries, i) != sweep_entries.end()) {
      // The entries of a coerced window write report the window the library holds, whatever the read-back equality
      // of §2e step 5 would say.
      result.outcome = Outcome::coerced;
    } else if (same_as_requested(id, requested, result.value)) {
      result.outcome = Outcome::applied;
    } else {
      result.outcome = Outcome::coerced;
    }
    report.results.push_back(std::move(result));
  }
  Values const after = snapshot();
  bool shaped = false;
  for (std::size_t i = 0; i < after.size(); ++i) {
    if (values_equal(before[i].second, after[i].second)) {
      continue;
    }
    report.changed.push_back(after[i]);
    Parameter const &p = schema_.parameters[i];
    shaped = shaped || p.shapes_data;
  }
  if (shaped) {
    ++settings_sequence_;
  }
  report.settings_sequence = settings_sequence_;
  return report;
}

} // namespace

Result<std::unique_ptr<Device>> open_rsa(Api api, std::string_view serial, Host &host, Progress &progress, Clock const &clock) {
  Claim &c = claim();
  // Step 1: take the claim; a disconnect still running is waited for.
  {
    std::unique_lock lock{c.mutex};
    auto const deadline = clock.now() + claim_deadline;
    bool busy = false;
    steady_time busy_end{};
    while (c.serial) {
      if (c.phase != Phase::disconnecting) {
        return std::unexpected{Error{Code::busy, "RSA " + *c.serial + " is already open in this process", {}}};
      }
      lock.unlock();
      auto const now = clock.now();
      if (progress.stop_requested() != StopReason::none) {
        if (busy) {
          progress.not_busy();
        }
        return std::unexpected{Error{Code::cancelled, "cancelled while waiting for the previous disconnect", {}}};
      }
      if (now >= deadline) {
        if (busy) {
          progress.not_busy();
        }
        return std::unexpected{Error{Code::busy, "the previous disconnect has not finished", {}}};
      }
      if (!busy || now + 5s >= busy_end) {
        busy_end = now + connect_busy;
        progress.busy_until(busy_end, "waiting for the previous disconnect");
        busy = true;
      }
      lock.lock();
      c.cv.wait_for(lock, claim_slice, [&] { return !c.serial; });
    }
    c.serial = std::string{serial};
    c.phase = Phase::connecting;
    lock.unlock();
    if (busy) {
      progress.not_busy();
    }
  }
  struct Release {
    bool armed = true;
    ~Release() {
      if (armed) {
        release_claim();
      }
    }
  } release;

  // Steps 2 and 3.
  std::array<char, v::DEVINFO_MAX_STRLEN + 1> version{};
  if (int const status = api.DEVICE_GetAPIVersion(version.data()); status != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_GetAPIVersion", status)};
  }
  if (std::string_view{version.data()} == "2.0.0096") {
    return std::unexpected{Error{Code::unsupported, "RSA API 2.0.0096 is not supported", {}}};
  }
  int found = 0;
  std::array<int, v::DEVSRCH_MAX_NUM_DEVICES> ids{};
  std::array<std::array<char, v::DEVSRCH_SERIAL_MAX_STRLEN>, v::DEVSRCH_MAX_NUM_DEVICES> serials{};
  std::array<std::array<char, v::DEVSRCH_TYPE_MAX_STRLEN>, v::DEVSRCH_MAX_NUM_DEVICES> types{};
  if (int const status = api.DEVICE_Search(&found, ids.data(), reinterpret_cast<char(*)[v::DEVSRCH_SERIAL_MAX_STRLEN]>(serials.data()),
                                           reinterpret_cast<char(*)[v::DEVSRCH_TYPE_MAX_STRLEN]>(types.data()));
      status != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_Search", status)};
  }
  std::optional<int> device_id;
  for (int i = 0; i < std::min(found, static_cast<int>(v::DEVSRCH_MAX_NUM_DEVICES)); ++i) {
    auto const index = static_cast<std::size_t>(i);
    serials[index].back() = '\0';
    if (std::string_view{serials[index].data()} == serial) {
      device_id = ids[index];
      break;
    }
  }
  if (!device_id) {
    return std::unexpected{Error{Code::invalid_argument, "no RSA with the serial number " + std::string{serial}, {}}};
  }

  // Step 4.
  progress.busy_until(clock.now() + connect_busy, "connecting to the analyzer");
  int const connected = api.DEVICE_Connect(*device_id);
  progress.not_busy();
  if (connected != v::noError) {
    return std::unexpected{status_error(api, "DEVICE_Connect", connected)};
  }
  release.armed = false; // the device owns the claim now; its destructor runs the close sequence on a failed open
  auto device = std::make_unique<RsaDevice>(api, std::string{serial}, host, clock);
  if (auto const opened = device->initialize(); !opened) {
    return std::unexpected{opened.error()};
  }
  set_phase(Phase::connected);
  return device;
}

std::optional<std::string> claimed_serial() {
  std::scoped_lock const lock{claim().mutex};
  return claim().serial;
}

bool wait_until_released(std::chrono::milliseconds timeout) {
  Claim &c = claim();
  std::unique_lock lock{c.mutex};
  return c.cv.wait_for(lock, timeout, [&] { return !c.serial; });
}

// ---- driver ----

RsaDriver::RsaDriver(std::move_only_function<Result<Api>()> loader, std::function<std::vector<transport::UsbDevice>()> list_usb)
    : loader_(std::move(loader)), list_usb_(std::move(list_usb)) {}

std::string_view RsaDriver::name() const {
  return "rsa";
}

namespace {

// §1: vendor 0699, a product starting "RSA" and a USB serial; the product ID is not matched.
bool is_rsa(transport::UsbDevice const &usb) {
  return usb.vendor_id == 0x0699 && usb.product.starts_with("RSA") && !usb.serial.empty();
}

} // namespace

std::vector<Found> RsaDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  auto const held = claimed_serial();
  for (transport::UsbDevice const &usb : context.usb) {
    if (!is_rsa(usb) || std::ranges::any_of(found, [&](Found const &f) { return f.serial == usb.serial; })) {
      continue;
    }
    Found entry;
    entry.address = "rsa:" + usb.serial;
    entry.label = "Tektronix " + usb.product + " " + usb.serial;
    entry.serial = usb.serial;
    entry.in_use = std::ranges::find(context.open, entry.address) != context.open.end() || (held && *held == usb.serial);
    found.push_back(std::move(entry));
  }
  return found;
}

Result<std::unique_ptr<Device>> RsaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed) {
    return std::unexpected{parsed.error()};
  }
  if (parsed->plugin != "rsa") {
    return std::unexpected{Error{Code::invalid_argument, "not an rsa address: " + std::string{address}, {}}};
  }
  if (!parsed->options.empty()) {
    return std::unexpected{Error{Code::invalid_argument, "rsa has no address option " + parsed->options.begin()->first, {}}};
  }
  std::string const &serial = parsed->locator;
  auto const usb = list_usb_();
  if (!std::ranges::any_of(usb, [&](transport::UsbDevice const &d) { return is_rsa(d) && d.serial == serial; })) {
    return std::unexpected{Error{Code::invalid_argument, "no RSA with the serial number " + serial, {}}};
  }
  if (!api_) {
    auto loaded = loader_();
    if (!loaded) {
      return std::unexpected{loaded.error()};
    }
    api_ = *loaded;
  }
  return open_rsa(*api_, serial, host, progress, clock_);
}

} // namespace rfbench::plugins::rsa
