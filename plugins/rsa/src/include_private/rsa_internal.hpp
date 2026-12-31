#ifndef RFBENCH_PLUGIN_RSA_INTERNAL_HPP
#define RFBENCH_PLUGIN_RSA_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "choices.hpp"
#include "dpx.hpp"
#include "engine.hpp"
#include "nmea.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"
#include "units.hpp"
#include "write_state.hpp"

namespace rfbench::plugins::rsa {

using std::views::enumerate;
using std::views::iota;

namespace v = vendor;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

// The library does not report these ranges.
constexpr double min_ref_level_dbm = -130.0;
constexpr double max_ref_level_dbm = 30.0;
constexpr double max_attenuation_db = 51.0;
// RSA500A data sheet: +33 dBm from 20 dB attenuation up, +20 dBm below it, and +13 dBm below 10 MHz whatever the attenuation.
constexpr double safe_input_high_dbm = 33.0;
constexpr double safe_input_low_attenuation_dbm = 20.0;
constexpr double safe_input_low_frequency_dbm = 13.0;
constexpr double safe_input_min_attenuation_db = 20.0;
constexpr double safe_input_min_center_hz = 10e6;
constexpr double min_display_range_db = 10.0;
constexpr double max_display_range_db = 200.0;

// The library NUL-terminates a field within its length.
inline std::string_view text_of(char const *field) { return std::string_view{field, strnlen(field, v::DEVINFO_MAX_STRLEN)}; }

// The longest IQ block is 2.25 s at every bandwidth (bench).
constexpr double min_sweep_time_s = 0.001;
constexpr double max_sweep_time_s = 2.2;
constexpr double default_sweep_time_s = 0.1;
// A sample's power is (I² + Q²) / (2 · 50) W (bench).
constexpr double iq_load_ohm = 50.0;
constexpr int min_iq_length = 2; // the shortest record the library took on the bench
// The rate is 56 MS/s / 2^N, N 0 to 12, the widest bandwidth 5/7 of it; a block's timestamp counts ticks of the 112 MHz clock.
constexpr double stream_max_rate_hz = 56e6;
constexpr int stream_rate_steps = 13;
constexpr double stream_bandwidth_ratio = 5.0 / 7.0;
constexpr double stream_tick_hz = 112e6;

enum class Mode : std::uint8_t { analyzer, iq, dpx };

// library.cpp
enum class Kind : std::uint8_t { disconnected, unsupported, timeout, transfer, rejecting, unavailable, other };

[[nodiscard]] Kind classify(int status);
[[nodiscard]] bool ends_write(Kind kind);
[[nodiscard]] device::Code code_of(Kind kind);
[[nodiscard]] std::string status_text(Api const &api, std::string_view function, int status);
[[nodiscard]] device::Error status_error(Api const &api, std::string_view function, int status, device::Id id = {});

// One bit per group of Gets; a read asks for the groups its ids need.
using GroupFlags = std::uint32_t;
constexpr GroupFlags center_group = 1U << 0;
constexpr GroupFlags settings_group = 1U << 1;
constexpr GroupFlags reference_group = 1U << 2;
constexpr GroupFlags attenuation_auto_group = 1U << 3;
constexpr GroupFlags attenuation_group = 1U << 4;
constexpr GroupFlags preamp_group = 1U << 5;
constexpr GroupFlags detector_group = 1U << 6;
constexpr GroupFlags generator_group = 1U << 7;
constexpr GroupFlags over_temperature_group = 1U << 8;
constexpr GroupFlags warmup_group = 1U << 9;
constexpr GroupFlags alignment_group = 1U << 10;
constexpr GroupFlags gnss_group = 1U << 11;
constexpr GroupFlags trigger_group = 1U << 12;
constexpr GroupFlags clock_group = 1U << 13;
constexpr GroupFlags receiver_group = 1U << 14;
constexpr GroupFlags position_group = 1U << 15;
constexpr GroupFlags correction_group = 1U << 16;
constexpr GroupFlags reference_time_group = 1U << 17;
constexpr GroupFlags power_group = 1U << 18;
constexpr GroupFlags stream_group = 1U << 19; // IQ mode only
// A write that names a clock, GNSS or GPS id reads the whole GNSS family back as well (family_groups).
constexpr GroupFlags write_groups = center_group | settings_group | reference_group | attenuation_auto_group | attenuation_group | preamp_group |
                                    detector_group | trigger_group | generator_group;
constexpr GroupFlags status_groups = over_temperature_group | warmup_group | alignment_group;
constexpr GroupFlags family_groups = clock_group | gnss_group | receiver_group | position_group | correction_group | reference_time_group;
constexpr GroupFlags poll_groups = status_groups | receiver_group | position_group | correction_group | reference_time_group | power_group;
constexpr GroupFlags all_groups = write_groups | status_groups | gnss_group | family_groups | power_group;

struct StreamOrigin {
  std::uint64_t ticks = 0;
  std::uint64_t sequence = 0;
  std::uint64_t next_ticks = 0; // where the block after the last one starts
};

// The last read-back of everything the library reports.
struct ReadBack {
  double center_hz = 0;
  v::Spectrum_Settings settings{};
  double reference_dbm = 0;
  bool auto_attenuation = false;
  double attenuation_db = 0; // positive; the library's value is negative
  bool preamp = false;
  std::array<bool, 3> trace_enabled = {true, false, false};
  std::array<v::SpectrumDetectors, 3> trace_detector = {v::SpectrumDetector_PosPeak, v::SpectrumDetector_PosPeak, v::SpectrumDetector_PosPeak};
  v::TriggerMode trigger_mode = v::freeRun;
  v::TriggerSource trigger_source = v::TriggerSourceExternal;
  v::TriggerTransition trigger_transition = v::TriggerTransitionLH;
  double trigger_level_dbm = 0;
  double trigger_position_percent = 50;
  bool generator_on = false;
  double generator_dbm = 0; // valid while generator_on
  bool over_temperature = false;
  bool warmed_up = false;
  bool alignment_needed = false;
  bool gnss_power = false;
  v::FREQREF_SOURCE ref_source = v::FRS_INTERNAL;
  std::optional<double> ref_rate_hz; // no value while the library says the external reference is not enabled
  bool gnss_enabled = false;
  std::optional<v::GNSS_SATSYS> gnss_system; // no value while the receiver is off
  std::optional<Gga> position;               // no value while no fix is valid
  v::GFR_MODE correction_mode = v::GFRM_OFF;
  v::GFR_STATE correction_state = v::GFRS_OFF;
  v::GFR_QUALITY correction_quality = v::GFRQ_INVALID;
  bool time_align = false;
  bool time_aligned = false;
  v::REFTIME_SRC reference_time = v::RTSRC_NONE;
  v::POWER_INFO power{};
  // The bandwidth range is read at open, the others are what the last zero-span write set.
  double iq_min_bandwidth_hz = 0;
  double iq_max_bandwidth_hz = 0;
  double iq_bandwidth_hz = 0;
  double iq_rate_hz = 0;
  int iq_length = 0;
  // The bandwidth range is read at open.
  double stream_min_bandwidth_hz = 0;
  double stream_max_bandwidth_hz = 0;
  double stream_bandwidth_hz = 0;
  double stream_rate_hz = 0;
  // Of the last frame's acqDataStatus and the event status polled after it.
  bool adc_overrange = false;
  bool ref_osc_unlock = false;
  bool low_supply = false;
  bool data_lost = false;
  bool event_overrange = false;
  bool event_trigger = false;
  bool event_1pps = false;
};

// The acquisition updates them by itself and reports them with Sink::changed.
constexpr std::array<char const *, 7> acquisition_flag_ids = {"status.adc_overrange", "status.ref_osc_unlock",  "status.low_supply",
                                                              "status.data_lost",     "status.event_overrange", "status.event_trigger",
                                                              "status.event_1pps"};

// Started and not yet delivered, with what its frame carries.
struct Pending {
  SteadyTime start;
  WallTime time_start;
  std::uint64_t settings_sequence = 0;
  double estimate_s = 0;
  device::Grid grid;
  device::Values provenance;
  std::vector<v::SpectrumTraces> traces; // the enabled traces, trace 1 first, and the unit of their channels
  std::string unit;
  // One IQ block of iq_length samples; the frame holds the grid's count of points.
  bool zero_span = false;
  int iq_length = 0;
  std::array<v::SpectrumDetectors, 3> detectors{}; // the detector of each trace, for the reduction of the block
  v::SpectrumVerticalUnits vertical_unit = v::SpectrumVerticalUnit_dBm;
};

enum class Wait : std::uint8_t { ready, stopped, waiting_for_trigger };

// schema.cpp
[[nodiscard]] device::Parameter make_parameter(device::Id const &id, std::string const &label, std::string description, device::Type type,
                                               device::Access access, std::string unit, bool shapes, std::string tag);
void add_choices(device::Parameter &parameter, std::span<Named const> table);

// The entries of one step share its call: it is created at the first of them.
void share_step(WriteState &state, Step::Op kind, std::size_t entry, double number = 0);

struct Get;      // one Get of the read-back list (read.cpp)
struct DpxImage; // what one DPX frame buffer holds (dpx.cpp)

// Every method runs on the runner's one thread; the only other thread is the detached close of the destructor.
class RsaDevice final : public device::Device {
public:
  /** `api` is kept for the life of the claim. */
  RsaDevice(Api api, std::string serial, device::Host &host, device::Clock const &clock);

  /** A detached thread disconnects, so close returns at once. No output is switched off. */
  ~RsaDevice() override;
  RsaDevice(RsaDevice const &) = delete;
  RsaDevice &operator=(RsaDevice const &) = delete;
  RsaDevice(RsaDevice &&) = delete;
  RsaDevice &operator=(RsaDevice &&) = delete;

  /** Changes nothing on the device: no preset, no default, no output switched off. */
  device::Result<void> initialize();

  device::Schema schema() override { return built_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // library.cpp
  [[nodiscard]] device::Result<void> check(std::string_view function, int status, device::Id const &id = {}) const;

  // read.cpp
  /** An unavailable status of a GNSS Get reads as "not on". */
  device::Result<void> refresh(GroupFlags groups);
  device::Result<void> refresh_settings(GroupFlags groups);
  device::Result<void> refresh_stream(GroupFlags groups);
  device::Result<void> refresh_trigger(GroupFlags groups);
  device::Result<void> refresh_outputs(GroupFlags groups);
  device::Result<void> refresh_status(GroupFlags groups);
  device::Result<void> refresh_reference(GroupFlags groups);
  device::Result<void> refresh_gnss(GroupFlags groups);
  device::Result<void> refresh_receiver();
  device::Result<void> run_gets(std::span<Get const> gets, GroupFlags groups);
  device::Result<void> refresh_platform(GroupFlags groups);
  device::Result<void> read_nav_messages();
  device::Result<void> read_power();

  // values.cpp
  // One row per parameter that is read: its Gets (0: none) and the value held of it.
  struct Reading {
    std::string_view id;
    GroupFlags groups;
    device::Value (*held)(RsaDevice const &device);
  };
  [[nodiscard]] static Reading const *reading_of(std::string_view id);
  [[nodiscard]] static GroupFlags groups_of(std::string_view id);
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] double rbw_in_use() const { return zero_span ? read_back.iq_bandwidth_hz : read_back.settings.actualRBW; }
  /** The unit of `ref_level`: `held` in the analyzer, else dBm as the frames of the other modes. */
  [[nodiscard]] v::SpectrumVerticalUnits level_unit(v::SpectrumVerticalUnits held) const {
    return mode == Mode::analyzer ? held : v::SpectrumVerticalUnit_dBm;
  }

  // schema.cpp
  void add_reference_parameters(std::vector<device::Parameter> &list) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values provenance_now() const;
  /** `every_sweep_setting` keeps those of the other span mode: a write that changes the span is checked against it. */
  [[nodiscard]] device::Schema build_schema(bool every_sweep_setting = false) const;
  [[nodiscard]] device::Schema build_iq_schema(device::Schema schema) const;

  // dpx.cpp
  [[nodiscard]] device::Schema build_dpx_schema(device::Schema schema) const;
  [[nodiscard]] std::optional<device::Value> dpx_value_of(device::Id const &id) const;
  [[nodiscard]] static std::string check_dpx_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  int configure_dpx(DpxSettings settings, char const *&function);
  device::Result<void> start_dpx();
  device::Result<void> acquire_dpx(device::Sink &sink);
  /** The buffer is given back before anything is reported. */
  device::Result<DpxImage> copy_dpx_buffer(bool images);
  device::Result<void> take_dpx_frame(device::Sink &sink, device::Values const &provenance);

  // write_entries.cpp
  void validate_entries(device::Values const &changes, WriteState &state);
  [[nodiscard]] std::string check_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] std::string check_stream_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state) const;
  [[nodiscard]] std::string check_settings_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state) const;
  [[nodiscard]] std::string check_setter_entry(Setter const &setter, device::Value const &value, std::size_t index, WriteState &state) const;
  [[nodiscard]] static std::string check_trace_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] static std::string check_generator_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  static void check_plugin_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  void plan_sweep(device::Values const &changes, WriteState &state);

  // write.cpp
  static void add_iq_config_step(device::Values const &changes, WriteState &state);
  int send_step(Step const &step, WriteState &state, char const *&function);
  device::Result<void> send_steps(device::Values const &changes, WriteState &state);
  void drop_window(std::string const &message, WriteState &state) const;
  device::Result<void> restore_center(device::Values const &changes, std::string const &message, WriteState &state);
  void fail_generator_entries(WriteState &state, device::Values const &changes, std::optional<double> const &level_before);
  device::WriteReport build_report(device::Values const &changes, WriteState const &state, device::Values const &before);

  // acquire.cpp
  device::Result<Wait> wait_ready(device::Progress &progress, bool acquiring);
  void deliver_held_frame(device::Sink &sink);
  device::Result<void> end_acquire(device::StopReason stop);
  device::Result<void> start_measurement();
  device::Result<void> start_stream();
  device::Result<void> finish_stream(device::StopReason stop);
  device::Result<void> acquire_stream(device::Sink &sink);
  device::Result<device::Values> preset();
  device::Result<void> stop_run();
  static void fit_dpx_step(WriteState &state);
  device::Result<void> fit_window();
  device::Result<device::WriteReport> write_changes(device::Values const &changes);
  device::Result<bool> apply_mode(device::Values const &changes, WriteState &state);
  device::Result<void> arm_acquisition();
  device::Result<std::vector<device::Channel>> read_spectrum_channels(Pending const &acquisition, std::uint16_t &status);
  device::Result<std::vector<device::Channel>> read_iq_channels(Pending const &acquisition, std::uint16_t &status);
  int configure_iq(WriteState const &state, char const *&function);
  device::Result<device::Frame> take_trace(Pending acquisition);
  [[nodiscard]] std::vector<v::SpectrumTraces> enabled_traces() const;
  device::Result<void> finish_pending(device::Progress &progress);
  device::Result<void> poll_status(device::Sink &sink);
  device::Result<void> read_events();
  void take_status(std::uint32_t status);
  void flag_frame(device::Frame &frame, std::uint32_t status) const;
  void report_acquisition_flags(device::Sink &sink);
  /** Those of `ids` in the schema that differ from what was last told. */
  void report_changes(device::Sink &sink, std::span<device::Id const> ids);
  void seed_told();
  device::Result<device::Values> align(device::Progress &progress);
  device::Result<device::Values> store_reference();

  Api api;
  std::string serial;
  device::Host &host;
  device::Clock const &clock;

  v::DEVICE_INFO info{};
  device::Schema built_schema;
  v::Spectrum_Limits limits{};
  double min_center_hz = 0;
  double max_center_hz = 0;
  bool generator_installed = false;
  bool gnss_installed = false;
  bool power_installed = false;             // POWER_GetStatus answered at open
  std::string nmea_pending;                 // the bytes of GNSS_GetNavMessageData after the last complete line
  std::map<device::Id, device::Value> told; // what the host was last told of the values the plugin reads by itself

  ReadBack read_back;
  std::optional<double> generator_level_copy; // the level the library cannot report while the output is off
  double display_range_db = 100;              // the plugin-side display range; the library has none
  bool continuous = true;
  Mode mode = Mode::analyzer;
  DpxSettings dpx;           // the settings of the DPX mode
  double dpx_min_rbw_hz = 0; // the RBW range of the DPX span, from the last configuration
  double dpx_max_rbw_hz = 0;
  std::optional<SteadyTime> dpx_image_time;   // when the last 2-D frames went out
  std::array<WallTime, 3> dpx_frame_time{};   // the end of the last frame of the trace, persistence and spectrogram streams
  std::optional<StreamOrigin> stream_origin;  // the timestamp of the settings sequence's first block
  bool stream_restarted = false;              // the next block follows a start of the stream
  bool zero_span = false;                     // the span is 0: the acquisitions are IQ blocks
  double sweep_time_s = default_sweep_time_s; // the window of a zero-span sweep; the library has no sweep time
  double rbw_asked_hz = 0;                    // sent again with each settings write: the one read back would creep
  bool armed = false;
  Engine engine;
  bool busy_set = false; // the busy state currently reported to the Progress
  bool low_supply_logged = false;
  std::uint64_t settings_sequence = 1;

  std::optional<Pending> pending;
  std::optional<device::Frame> held_frame; // a frame finished by read or run, delivered by the next acquire
  std::optional<std::chrono::steady_clock::duration> last_duration;
  std::uint64_t last_duration_sequence = 0;
  SteadyTime last_poll;
};

} // namespace rfbench::plugins::rsa

#endif
