#ifndef RFBENCH_PLUGIN_RSA_INTERNAL_HPP
#define RFBENCH_PLUGIN_RSA_INTERNAL_HPP

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"

// The rsa plugin's internal interface: the RsaDevice class, the structs the read-back, the write and the acquire run
// through, the shared tables and constants and the helpers that more than one source file shares; everything else stays
// file-local.

namespace rfbench::plugins::rsa {

using std::views::enumerate;
using std::views::iota;

namespace v = vendor;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

// The fixed ranges that the library does not report: the reference level in dBm, the attenuation and the plugin-side
// display range in dB.
constexpr double min_ref_level_dbm = -130.0;
constexpr double max_ref_level_dbm = 30.0;
constexpr double max_attenuation_db = 51.0;
// The maximum safe input power of the RSA500A data sheet: +33 dBm from 20 dB attenuation up, +20 dBm below it, and +13
// dBm below 10 MHz whatever the attenuation.
constexpr double safe_input_high_dbm = 33.0;
constexpr double safe_input_low_attenuation_dbm = 20.0;
constexpr double safe_input_low_frequency_dbm = 13.0;
constexpr double safe_input_min_attenuation_db = 20.0;
constexpr double safe_input_min_center_hz = 10e6;
constexpr double min_display_range_db = 10.0;
constexpr double max_display_range_db = 200.0;
// The axes of the position, in degrees.
constexpr double max_latitude_deg = 90.0;
constexpr double max_longitude_deg = 180.0;

// A name of one of the tables below: the id the schema shows, its label, the vendor's value and the choice's tag_value
// ("" when the tables below do not carry one; the trigger tables do).
struct Named {
  char const *id;
  char const *label;
  int value;
  char const *tag_value = "";
};

// The FFT windows and the detectors of the schema, in schema order.
constexpr std::array<Named, 6> windows = {{{.id = "kaiser", .label = "Kaiser", .value = v::SpectrumWindow_Kaiser},
                                           {.id = "mil_6db", .label = "MIL 6 dB", .value = v::SpectrumWindow_Mil6dB},
                                           {.id = "blackman_harris", .label = "Blackman-Harris", .value = v::SpectrumWindow_BlackmanHarris},
                                           {.id = "rectangle", .label = "Rectangle", .value = v::SpectrumWindow_Rectangle},
                                           {.id = "flat_top", .label = "Flat top", .value = v::SpectrumWindow_FlatTop},
                                           {.id = "hann", .label = "Hann", .value = v::SpectrumWindow_Hann}}};
constexpr std::array<Named, 4> detectors = {{{.id = "peak", .label = "Positive peak", .value = v::SpectrumDetector_PosPeak},
                                             {.id = "neg_peak", .label = "Negative peak", .value = v::SpectrumDetector_NegPeak},
                                             {.id = "rms", .label = "RMS", .value = v::SpectrumDetector_AverageVRMS},
                                             {.id = "sample", .label = "Sample", .value = v::SpectrumDetector_Sample}}};
// The trigger choices: the shared ids, the vendor's enum and the choice's tag_value — the ids that are not a shared
// tag_value carry `vendor:`.
constexpr std::array<Named, 2> trigger_modes = {{{.id = "auto", .label = "Auto", .value = v::freeRun, .tag_value = "auto"},
                                                 {.id = "normal", .label = "Normal", .value = v::triggered, .tag_value = "normal"}}};
constexpr std::array<Named, 3> trigger_sources = {
    {{.id = "external", .label = "External", .value = v::TriggerSourceExternal, .tag_value = "external"},
     {.id = "video", .label = "Video (IF power)", .value = v::TriggerSourceIFPowerLevel, .tag_value = "video"},
     {.id = "time", .label = "Time", .value = v::TriggerSourceTime, .tag_value = "vendor:time"}}};
constexpr std::array<Named, 3> trigger_transitions = {
    {{.id = "rising", .label = "Rising", .value = v::TriggerTransitionLH, .tag_value = "rising"},
     {.id = "falling", .label = "Falling", .value = v::TriggerTransitionHL, .tag_value = "falling"},
     {.id = "either", .label = "Either", .value = v::TriggerTransitionEither, .tag_value = "vendor:either"}}};

// The vertical units of the schema's unit.power: id, label and tag_value are the unit symbol.
constexpr std::array<Named, 5> units = {{{.id = "dBm", .label = "dBm", .value = v::SpectrumVerticalUnit_dBm, .tag_value = "dBm"},
                                         {.id = "W", .label = "W", .value = v::SpectrumVerticalUnit_Watt, .tag_value = "W"},
                                         {.id = "V", .label = "V", .value = v::SpectrumVerticalUnit_Volt, .tag_value = "V"},
                                         {.id = "A", .label = "A", .value = v::SpectrumVerticalUnit_Amp, .tag_value = "A"},
                                         {.id = "dBmV", .label = "dBmV", .value = v::SpectrumVerticalUnit_dBmV, .tag_value = "dBmV"}}};

// The reference, GNSS, time and power choices: the ids, the vendor's enum and the tag_values (the ones that are no
// shared id carry `vendor:`).
constexpr std::array<Named, 4> clock_sources = {
    {{.id = "internal", .label = "Internal", .value = v::FRS_INTERNAL, .tag_value = "internal"},
     {.id = "external", .label = "External (10 MHz input)", .value = v::FRS_EXTREF, .tag_value = "external"},
     {.id = "gnss", .label = "GNSS", .value = v::FRS_GNSS, .tag_value = "vendor:gnss"},
     {.id = "user", .label = "User setting", .value = v::FRS_USER, .tag_value = "vendor:user"}}};
constexpr std::array<Named, 5> satellite_systems = {{{.id = "gps_glonass", .label = "GPS and GLONASS", .value = v::GNSS_GPS_GLONASS},
                                                     {.id = "gps_beidou", .label = "GPS and BeiDou", .value = v::GNSS_GPS_BEIDOU},
                                                     {.id = "gps", .label = "GPS", .value = v::GNSS_GPS},
                                                     {.id = "glonass", .label = "GLONASS", .value = v::GNSS_GLONASS},
                                                     {.id = "beidou", .label = "BeiDou", .value = v::GNSS_BEIDOU}}};
constexpr std::array<Named, 4> correction_modes = {{{.id = "off", .label = "Off", .value = v::GFRM_OFF},
                                                    {.id = "freq_track", .label = "Frequency tracking", .value = v::GFRM_FREQTRACK},
                                                    {.id = "phase_track", .label = "Phase tracking", .value = v::GFRM_PHASETRACK},
                                                    {.id = "hold", .label = "Hold", .value = v::GFRM_HOLD}}};
constexpr std::array<Named, 5> correction_states = {{{.id = "off", .label = "Off", .value = v::GFRS_OFF},
                                                     {.id = "acquiring", .label = "Acquiring", .value = v::GFRS_ACQUIRING},
                                                     {.id = "freq_tracking", .label = "Frequency tracking", .value = v::GFRS_FREQTRACKING},
                                                     {.id = "phase_tracking", .label = "Phase tracking", .value = v::GFRS_PHASETRACKING},
                                                     {.id = "holding", .label = "Holding", .value = v::GFRS_HOLDING}}};
constexpr std::array<Named, 4> correction_qualities = {{{.id = "invalid", .label = "Invalid", .value = v::GFRQ_INVALID},
                                                        {.id = "low", .label = "Low", .value = v::GFRQ_LOW},
                                                        {.id = "medium", .label = "Medium", .value = v::GFRQ_MEDIUM},
                                                        {.id = "high", .label = "High", .value = v::GFRQ_HIGH}}};
constexpr std::array<Named, 4> reference_time_sources = {{{.id = "none", .label = "None", .value = v::RTSRC_NONE},
                                                          {.id = "system", .label = "System clock", .value = v::RTSRC_SYSTEM},
                                                          {.id = "gnss", .label = "GNSS", .value = v::RTSRC_GNSS},
                                                          {.id = "user", .label = "User", .value = v::RTSRC_USER}}};
// `position.fix`: `none` until a GGA sentence reports a fix quality above 0, then the NMEA quality of that sentence,
// the value being the quality number.
constexpr std::array<Named, 9> position_fixes = {{{.id = "none", .label = "No fix", .value = 0, .tag_value = "none"},
                                                  {.id = "gps", .label = "GPS", .value = 1, .tag_value = "vendor:gps"},
                                                  {.id = "dgps", .label = "DGPS", .value = 2, .tag_value = "vendor:dgps"},
                                                  {.id = "pps", .label = "PPS", .value = 3, .tag_value = "vendor:pps"},
                                                  {.id = "rtk", .label = "RTK", .value = 4, .tag_value = "vendor:rtk"},
                                                  {.id = "float_rtk", .label = "Float RTK", .value = 5, .tag_value = "vendor:float_rtk"},
                                                  {.id = "estimated", .label = "Estimated", .value = 6, .tag_value = "vendor:estimated"},
                                                  {.id = "manual", .label = "Manual", .value = 7, .tag_value = "vendor:manual"},
                                                  {.id = "simulation", .label = "Simulation", .value = 8, .tag_value = "vendor:simulation"}}};

// The load the levels of the linear units refer to, in ohm.
constexpr double load_ohm = 50.0;
// dBmV = dBm + 10 log10(load) + 30 dB.
inline double dbmv_offset_db() { return (10.0 * std::log10(load_ohm)) + 30.0; }

// True for the units that are not dB values (W, V, A).
inline bool unit_is_linear(v::SpectrumVerticalUnits unit) {
  return unit == v::SpectrumVerticalUnit_Watt || unit == v::SpectrumVerticalUnit_Volt || unit == v::SpectrumVerticalUnit_Amp;
}

// A level in dBm, the unit the API holds the reference level in, as the selected vertical unit shows it (50 ohm).
inline double from_dbm(double dbm, v::SpectrumVerticalUnits unit) {
  double const watt = std::pow(10.0, (dbm - 30.0) / 10.0);
  switch(unit) {
  case v::SpectrumVerticalUnit_Watt:
    return watt;
  case v::SpectrumVerticalUnit_Volt:
    return std::sqrt(watt * load_ohm);
  case v::SpectrumVerticalUnit_Amp:
    return std::sqrt(watt / load_ohm);
  case v::SpectrumVerticalUnit_dBmV:
    return dbm + dbmv_offset_db();
  default:
    return dbm;
  }
}

// The inverse of from_dbm; a linear value must be above 0.
inline double to_dbm(double level, v::SpectrumVerticalUnits unit) {
  switch(unit) {
  case v::SpectrumVerticalUnit_Watt:
    return (10.0 * std::log10(level)) + 30.0;
  case v::SpectrumVerticalUnit_Volt:
    return (10.0 * std::log10(level * level / load_ohm)) + 30.0;
  case v::SpectrumVerticalUnit_Amp:
    return (10.0 * std::log10(level * level * load_ohm)) + 30.0;
  case v::SpectrumVerticalUnit_dBmV:
    return level - dbmv_offset_db();
  default:
    return level;
  }
}

// The table entry of an id, nullptr when the table holds no such id.
template <std::size_t Count> Named const *find_named(std::array<Named, Count> const &table, std::string_view id) {
  for(Named const &named : table) {
    if(id == named.id) {
      return &named;
    }
  }
  return nullptr;
}

// The id a vendor value has in the table, "" when the table holds no such value.
template <std::size_t Count> std::string name_of(std::array<Named, Count> const &table, int value) {
  for(Named const &named : table) {
    if(named.value == value) {
      return named.id;
    }
  }
  return {};
}

// The text of one DEVICE_INFO field, which the library NUL-terminates within its length.
inline std::string_view text_of(char const *field) { return std::string_view{field, strnlen(field, v::DEVINFO_MAX_STRLEN)}; }

// The zero span: the sweep time's range and default; the longest IQ block is 2.25 s at every bandwidth (bench).
constexpr double min_sweep_time_s = 0.001;
constexpr double max_sweep_time_s = 2.2;
constexpr double default_sweep_time_s = 0.1;
// The IQ samples are volts across 50 ohm: the power of a sample is (I² + Q²) / (2 · 50) W (bench 2026-12-15).
constexpr double iq_load_ohm = 50.0;
constexpr int min_iq_length = 2; // the shortest record the library took on the bench
// The IQ stream: the rate is 56 MS/s / 2^N, N 0 to 12, and the widest bandwidth of a rate is 5/7 of it; a block's
// timestamp counts ticks of the 112 MHz sample clock.
constexpr double stream_max_rate_hz = 56e6;
constexpr int stream_rate_steps = 13;
constexpr double stream_bandwidth_ratio = 5.0 / 7.0;
constexpr double stream_tick_hz = 112e6;

// The DPX mode: the span, width and time ranges the plugin offers (the library reports the RBW range only), the fixed
// height of the bitmap, the longest rate of the two 2-D frames and the resolution of the spectrogram's lines. The
// traces come in W whatever the bitmap's unit is; the plugin asks for dBm.
constexpr double dpx_max_span_hz = 40e6;
constexpr std::array<double, 6> dpx_widths = {201, 401, 801, 1001, 3001, 5001};
constexpr std::array<double, 3> dpx_points_per_pixel = {1, 3, 5};
constexpr double dpx_min_level_dbm = -200.0;
constexpr double dpx_max_level_dbm = 50.0;
constexpr double dpx_min_level_range_db = 1.0;
constexpr double dpx_min_persistence_s = 0.05;
constexpr double dpx_max_persistence_s = 60.0;
constexpr double dpx_min_line_time_s = 0.001; // also the time resolution of the spectrogram
constexpr double dpx_max_line_time_s = 10.0;
constexpr auto dpx_image_every = std::chrono::milliseconds(100);
constexpr int dpx_trace_count = 3;
constexpr double sogram_steps = 254.0; // a spectrogram byte: 0 is the bottom level, 254 the top
constexpr std::array<Named, 5> dpx_trace_types = {{{.id = "average", .label = "Average", .value = v::TraceTypeAverage, .tag_value = "average"},
                                                   {.id = "max", .label = "Max", .value = v::TraceTypeMax, .tag_value = "vendor:max"},
                                                   {.id = "max_hold", .label = "Max hold", .value = v::TraceTypeMaxHold, .tag_value = "max_hold"},
                                                   {.id = "min", .label = "Min", .value = v::TraceTypeMin, .tag_value = "vendor:min"},
                                                   {.id = "min_hold", .label = "Min hold", .value = v::TraceTypeMinHold, .tag_value = "min_hold"}}};
// The spectrogram keeps no holds (header: DPX_SetSogramTraceType refuses them).
constexpr std::array<Named, 3> sogram_trace_types = {{{.id = "average", .label = "Average", .value = v::TraceTypeAverage},
                                                      {.id = "max", .label = "Max", .value = v::TraceTypeMax},
                                                      {.id = "min", .label = "Min", .value = v::TraceTypeMin}}};

// The DPX settings: the plugin holds them (the library reports back the actual RBW only) and sends all of them before
// every run of the DPX.
struct DpxSettings {
  double span_hz = 10e6;
  double rbw_hz = 100e3; // after a configuration: the library's actual RBW
  double width = 801;    // the bitmap's columns
  double points_per_pixel = 1;
  double top_dbm = 0;
  double bottom_dbm = -100;
  double persistence_s = 1;
  bool infinite_persistence = false;
  std::array<v::TraceType, dpx_trace_count> traces = {v::TraceTypeMaxHold, v::TraceTypeMin, v::TraceTypeAverage};
  bool spectrogram = false;
  double line_time_s = 0.1;
  v::TraceType spectrogram_trace = v::TraceTypeMax;
};

// What the device does.
enum class Mode : std::uint8_t { analyzer, iq, dpx };

// The vendor status sets (library.cpp).
enum class Kind : std::uint8_t { disconnected, unsupported, timeout, transfer, rejecting, unavailable, other };

[[nodiscard]] Kind classify(int status);
[[nodiscard]] bool ends_write(Kind kind);
[[nodiscard]] device::Code code_of(Kind kind);
[[nodiscard]] std::string status_text(Api const &api, std::string_view function, int status);
[[nodiscard]] device::Error status_error(Api const &api, std::string_view function, int status, device::Id id = {});

// The read-back groups: one bit per group of Gets; a read asks for the groups its ids need.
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
// The reference source and rate, the receiver switch and satellite system, the position, the two GNSS corrections, the
// reference time source and the power status.
constexpr GroupFlags clock_group = 1U << 13;
constexpr GroupFlags receiver_group = 1U << 14;
constexpr GroupFlags position_group = 1U << 15;
constexpr GroupFlags correction_group = 1U << 16;
constexpr GroupFlags reference_time_group = 1U << 17;
constexpr GroupFlags power_group = 1U << 18;
constexpr GroupFlags stream_group = 1U << 19; // the IQ stream's bandwidth and rate (IQ mode only)
// The groups a write reads back (the entries a write can affect), the status Gets of a poll and everything an open and a
// full read read. A write that names a clock, GNSS or GPS id reads the whole GNSS family back as well (family_groups).
constexpr GroupFlags write_groups = center_group | settings_group | reference_group | attenuation_auto_group | attenuation_group | preamp_group |
                                    detector_group | trigger_group | generator_group;
constexpr GroupFlags status_groups = over_temperature_group | warmup_group | alignment_group;
constexpr GroupFlags family_groups = clock_group | gnss_group | receiver_group | position_group | correction_group | reference_time_group;
constexpr GroupFlags poll_groups = status_groups | receiver_group | position_group | correction_group | reference_time_group | power_group;
constexpr GroupFlags all_groups = write_groups | status_groups | gnss_group | family_groups | power_group;

// The group of an id, 0 when the id reads no Gets.
inline GroupFlags groups_of(std::string_view id) {
  static std::map<std::string_view, GroupFlags> const table = {
      {"sweep.center", center_group},
      {"sweep.start", settings_group},
      {"sweep.stop", settings_group},
      {"sweep.span", settings_group},
      {"sweep.points", settings_group},
      {"rbw", settings_group},
      {"window", settings_group},
      {"ref_level", reference_group},
      {"attenuation.auto", attenuation_auto_group},
      {"attenuation", attenuation_group},
      {"preamp", preamp_group},
      {"max_input_level", center_group | attenuation_group},
      {"detector", detector_group},
      {"trace[2].enabled", detector_group},
      {"trace[2].detector", detector_group},
      {"trace[3].enabled", detector_group},
      {"trace[3].detector", detector_group},
      {"vbw", settings_group},
      {"vbw.enabled", settings_group},
      {"unit.power", settings_group},
      {"generator.frequency", center_group},
      {"iq.center", center_group},
      {"iq.sample_rate", stream_group},
      {"iq.bandwidth", stream_group},
      {"trigger.mode", trigger_group},
      {"trigger.source", trigger_group},
      {"trigger.slope", trigger_group},
      {"trigger.level", trigger_group},
      {"trigger.position", trigger_group},
      {"generator.output", generator_group},
      {"generator.level", generator_group},
      {"status.over_temperature", over_temperature_group},
      {"status.warmed_up", warmup_group},
      {"status.alignment_needed", alignment_group},
      {"gnss.antenna_power", gnss_group},
      {"clock.source", clock_group},
      {"clock.reference_rate", clock_group},
      {"gps.receiver", receiver_group},
      {"gnss.system", receiver_group},
      {"position.latitude", position_group | receiver_group},
      {"position.longitude", position_group | receiver_group},
      {"position.altitude", position_group | receiver_group},
      {"position.fix", position_group | receiver_group},
      {"position.satellites", position_group | receiver_group},
      {"gnss.freq_correction", correction_group},
      {"status.gnss_freq_correction", correction_group},
      {"status.gnss_freq_quality", correction_group},
      {"gnss.time_align", correction_group},
      {"status.gnss_time_aligned", correction_group},
      {"status.reference_time_source", reference_time_group},
      {"status.external_power", power_group},
      {"status.battery_present", power_group},
      {"status.battery_level", power_group},
      {"status.battery_charging", power_group},
      {"status.battery_over_temperature", power_group},
      {"status.battery_error", power_group},
  };
  auto const found = table.find(id);
  return found == table.end() ? GroupFlags{0} : found->second;
}

// Value equality: the variant has no operator==, so the alternatives are compared here.
inline bool values_equal(device::Value const &first, device::Value const &second) {
  if(first.index() != second.index()) {
    return false;
  }
  if(auto const *number = std::get_if<double>(&first); number != nullptr) {
    return *number == std::get<double>(second);
  }
  if(auto const *flag = std::get_if<bool>(&first); flag != nullptr) {
    return *flag == std::get<bool>(second);
  }
  if(auto const *integer = std::get_if<std::int64_t>(&first); integer != nullptr) {
    return *integer == std::get<std::int64_t>(second);
  }
  if(auto const *text = std::get_if<std::string>(&first); text != nullptr) {
    return *text == std::get<std::string>(second);
  }
  return true; // monostate
}

// What one GGA sentence says (NMEA 0183): the fix quality, and with a fix the coordinates in degrees (south and west
// negative), the altitude above mean sea level in m and the satellites in use.
struct Gga {
  int quality = 0;
  double latitude_deg = 0;
  double longitude_deg = 0;
  double altitude_m = 0;
  int satellites = 0;
};

// Parses one NMEA line (no line end): the GGA sentence of any talker, checked by its checksum when it has one; no value
// for another sentence or a malformed one (nmea.cpp).
[[nodiscard]] std::optional<Gga> parse_gga(std::string_view line);

// The position the receiver reports: no value while no fix is valid.
struct Position {
  int fix = 0; // the NMEA quality; 0 = none
  std::optional<double> latitude_deg;
  std::optional<double> longitude_deg;
  std::optional<double> altitude_m;
  std::optional<std::int64_t> satellites;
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
  Position position;
  v::GFR_MODE correction_mode = v::GFRM_OFF;
  v::GFR_STATE correction_state = v::GFRS_OFF;
  v::GFR_QUALITY correction_quality = v::GFRQ_INVALID;
  bool time_align = false;
  bool time_aligned = false;
  v::REFTIME_SRC reference_time = v::RTSRC_NONE;
  v::POWER_INFO power{};
  // The IQ block's settings for the zero span: the bandwidth range read at open, and the bandwidth, rate and record
  // length the last zero-span write set.
  double iq_min_bandwidth_hz = 0;
  double iq_max_bandwidth_hz = 0;
  double iq_bandwidth_hz = 0;
  double iq_rate_hz = 0;
  int iq_length = 0;
  // The IQ stream of the IQ mode: the bandwidth range read at open, and the bandwidth and rate the library holds.
  double stream_min_bandwidth_hz = 0;
  double stream_max_bandwidth_hz = 0;
  double stream_bandwidth_hz = 0;
  double stream_rate_hz = 0;
  // The flags of the last frame's acqDataStatus and the event status polled after it.
  bool adc_overrange = false;
  bool ref_osc_unlock = false;
  bool low_supply = false;
  bool data_lost = false;
  bool event_overrange = false;
  bool event_trigger = false;
  bool event_1pps = false;
};

// The ids the acquisition updates by itself and reports with Sink::changed.
constexpr std::array<char const *, 7> acquisition_flag_ids = {"status.adc_overrange", "status.ref_osc_unlock",  "status.low_supply",
                                                              "status.data_lost",     "status.event_overrange", "status.event_trigger",
                                                              "status.event_1pps"};

// One acquisition started and not yet delivered: when it began on both clocks, under which settings sequence, and the
// grid and provenance its frame carries.
struct Pending {
  SteadyTime start;
  WallTime time_start;
  std::uint64_t settings_sequence = 0;
  double estimate_s = 0;
  device::Grid grid;
  device::Values provenance;
  std::vector<v::SpectrumTraces> traces; // the enabled traces, trace 1 first, and the unit of their channels
  std::string unit;
  // A zero-span acquisition is one IQ block of iq_length samples; the frame holds the grid's count of points.
  bool zero_span = false;
  int iq_length = 0;
  std::array<v::SpectrumDetectors, 3> detectors{}; // the detector of each trace, for the reduction of the block
  v::SpectrumVerticalUnits vertical_unit = v::SpectrumVerticalUnit_dBm;
};

// What a ready wait ended with (acquire.cpp).
enum class Wait : std::uint8_t { ready, stopped, waiting_for_trigger };

// One vendor call a write sends, with the request entries it settles.
enum class WriteCallKind : std::uint8_t {
  center,
  settings,
  reference,
  auto_attenuation,
  attenuation,
  preamp,
  detector,
  trace_type,
  trigger_mode,
  trigger_source,
  trigger_transition,
  trigger_level,
  trigger_position,
  generator_on,
  generator_off,
  generator_level,
  keep_level,
  clock_source,
  gnss_enable,
  gnss_system,
  gnss_antenna,
  gnss_freq_correction,
  gnss_time_align,
  iq_config,
  iq_stream,
  dpx, // the whole DPX configuration
  no_call
};

struct WriteCall {
  WriteCallKind kind = WriteCallKind::no_call;
  double number = 0;
  bool flag = false;
  std::vector<std::size_t> entries; // indices into the request
};

// A call that sends something to the library (write.cpp).
inline bool has_call(WriteCallKind kind) { return kind != WriteCallKind::keep_level && kind != WriteCallKind::no_call; }

// What a write accumulates as it validates, sends and reads back (write.cpp).
struct WriteState {
  // The working values: the read-back moved by the entries before this one; a rejected sweep window goes back to the
  // initial center and span.
  double start_hz = 0;
  double stop_hz = 0;
  double center_hz = 0;
  double span_hz = 0;
  double initial_center_hz = 0;
  double initial_span_hz = 0;
  double sweep_time_s = 0;
  double rbw_hz = 0;
  std::int64_t points = 0;
  v::SpectrumWindows window = v::SpectrumWindow_Kaiser;
  bool vbw_enabled = false;
  double vbw_hz = 0;
  v::SpectrumVerticalUnits unit = v::SpectrumVerticalUnit_dBm;
  std::array<bool, 3> trace_enabled{};
  std::array<v::SpectrumDetectors, 3> trace_detector{};
  std::array<std::optional<std::size_t>, 3> trace_call; // the call index of traces 2 and 3
  bool auto_attenuation = false;
  bool generator_on = false;
  std::optional<double> level_dbm;
  // One rejection message per requested entry, in request order; no value when the entry was accepted.
  std::vector<std::optional<std::string>> rejected;
  // The vendor calls in request order, and the indices of the sweep entries of the request.
  std::vector<WriteCall> calls;
  std::vector<std::size_t> sweep_entries;
  // Set when the derived window fails a range check; it rejects every sweep entry and sends no sweep call.
  std::string sweep_problem;
  bool window_coerced = false; // an edge entry collapsed the window onto the written edge
  bool zero_span = false;      // the working span is 0
  bool generator_failed = false;
  // The two shared calls, created at their first entry; the indices address calls that validation does not erase.
  bool center_call = false;
  std::size_t center_call_index = 0;
  bool settings_call = false;
  std::size_t settings_call_index = 0;
  // The IQ stream's working bandwidth of an IQ-mode write and its one IQSTREAM_SetAcqBandwidth call.
  double stream_bandwidth_hz = 0;
  bool stream_call = false;
  std::size_t stream_call_index = 0;
  // The DPX mode's working settings and the one configuration call of its entries.
  DpxSettings dpx;
  bool dpx_call = false;
  std::size_t dpx_call_index = 0;
};

// One open analyzer. Every method runs on the runner's one thread; the only thread besides it is the detached close of
// the destructor.
class RsaDevice final : public device::Device {
public:
  /**
   * Creates the device around a connected unit; initialize() reads its state.
   *
   * @param api the vendor library, kept for the life of the claim
   * @param serial the unit's serial number
   * @param host where to log
   * @param clock the time source of every interval of the plugin
   */
  RsaDevice(Api api, std::string serial, device::Host &host, device::Clock const &clock);

  /**
   * Ends the session only: the claim goes to "disconnecting" and a detached thread stops the device's own running
   * acquisition and disconnects, so close returns at once. It switches no output off.
   */
  ~RsaDevice() override;
  RsaDevice(RsaDevice const &) = delete;
  RsaDevice &operator=(RsaDevice const &) = delete;
  RsaDevice(RsaDevice &&) = delete;
  RsaDevice &operator=(RsaDevice &&) = delete;

  /**
   * Reads the device's state after the connect: the identity, the installed functions, the limits and the whole
   * read-back list, and builds the schema. It changes nothing — no preset, no default, no output switched off.
   *
   * @return why the open failed, or nothing
   */
  device::Result<void> initialize();

  device::Schema schema() override { return built_schema; }
  using device::Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  // The vendor call results (library.cpp): the error of a call whose status is not noError.
  [[nodiscard]] device::Result<void> check(std::string_view function, int status, device::Id const &id = {}) const;

  // The read-back (read.cpp).
  /**
   * Calls the Gets of the groups in the order of the read-back list. An unavailable status of a GNSS Get reads as "not
   * on".
   *
   * @param groups the bits of the groups to read
   *
   * @return the error of the first Get that failed with an error status, or nothing
   */
  device::Result<void> refresh(GroupFlags groups);
  device::Result<void> refresh_settings(GroupFlags groups);
  device::Result<void> refresh_stream(GroupFlags groups);
  device::Result<void> refresh_trigger(GroupFlags groups);
  device::Result<void> refresh_outputs(GroupFlags groups);
  device::Result<void> refresh_status(GroupFlags groups);
  device::Result<void> refresh_reference(GroupFlags groups);
  device::Result<void> refresh_gnss(GroupFlags groups);
  device::Result<void> refresh_receiver();
  device::Result<void> refresh_corrections();
  device::Result<void> refresh_platform(GroupFlags groups);
  device::Result<void> read_nav_messages();
  device::Result<void> read_power();

  // The schema and the values (schema.cpp).
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Value reference_value_of(device::Id const &id) const;
  [[nodiscard]] device::Value power_or_flag_value_of(device::Id const &id) const;
  void add_reference_parameters(std::vector<device::Parameter> &list) const;
  [[nodiscard]] device::Values snapshot() const;
  [[nodiscard]] device::Values provenance_now() const;
  [[nodiscard]] device::Schema build_schema() const;
  [[nodiscard]] device::Schema build_iq_schema(device::Schema schema) const;

  // The DPX mode (dpx.cpp).
  [[nodiscard]] device::Schema build_dpx_schema(device::Schema schema) const;
  [[nodiscard]] std::optional<device::Value> dpx_value_of(device::Id const &id) const;
  [[nodiscard]] static std::string check_dpx_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  int configure_dpx(DpxSettings settings, char const *&function);
  device::Result<void> start_dpx();
  device::Result<void> acquire_dpx(device::Sink &sink);
  device::Result<void> take_dpx_frame(device::Sink &sink, device::Values const &provenance);

  // The write (write.cpp): the validation, the calls and their read-back.
  void validate_entries(device::Values const &changes, WriteState &state) const;
  [[nodiscard]] std::string check_sweep_entry(device::Id const &id, device::Value const &value, WriteState &state) const;
  [[nodiscard]] std::string check_settings_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state) const;
  [[nodiscard]] static std::string check_sweep_time_entry(device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] static std::string check_control_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] static std::string check_trace_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] static std::string check_trigger_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] std::string check_stream_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state) const;
  [[nodiscard]] static std::string check_reference_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  [[nodiscard]] static std::string check_generator_entry(device::Id const &id, device::Value const &value, std::size_t index, WriteState &state);
  void reject_sweep_entries(WriteState &state) const;
  device::Result<void> send_calls(device::Values const &changes, WriteState &state);
  static void reject_call_entries(WriteCall const &call, int status, std::string const &message, device::Values const &changes, WriteState &state);
  void fail_generator_entries(WriteState &state, device::Values const &changes, std::optional<double> const &level_before);
  device::WriteReport build_report(device::Values const &changes, WriteState const &state, device::Values const &before);

  // The acquire loop and the frames (acquire.cpp).
  device::Result<Wait> wait_ready(device::Progress &progress, bool acquiring);
  device::Result<void> start_measurement();
  device::Result<void> start_stream();
  device::Result<void> stop_stream();
  device::Result<void> finish_stream(device::StopReason stop);
  device::Result<void> acquire_stream(device::Sink &sink);
  device::Result<void> stop_run();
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
  void report_acquisition_flags(device::Sink &sink);
  device::Result<device::Values> align(device::Progress &progress);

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
  bool power_installed = false; // POWER_GetStatus answered at open
  std::string nmea_pending;     // the bytes of GNSS_GetNavMessageData after the last complete line
  device::Values acquisition_flags_reported;

  ReadBack read_back;
  std::optional<double> generator_level_copy; // the level the library cannot report while the output is off
  double display_range_db = 100;              // the plugin-side display range; the library has none
  bool continuous = true;
  Mode mode = Mode::analyzer;
  DpxSettings dpx;           // the settings of the DPX mode
  double dpx_min_rbw_hz = 0; // the RBW range of the DPX span, from the last configuration
  double dpx_max_rbw_hz = 0;
  bool dpx_enabled = false;                 // DPX_SetEnable(true) is in effect
  std::optional<SteadyTime> dpx_image_time; // when the last 2-D frames went out
  std::array<WallTime, 3> dpx_frame_time{}; // the end of the last frame of the trace, persistence and spectrogram streams
  bool streaming = false;                   // IQSTREAM_Start is in effect
  bool stream_origin_set = false;           // the timestamp of the settings sequence's first block
  std::uint64_t stream_origin_ticks = 0;
  std::uint64_t stream_origin_sequence = 0;
  bool zero_span = false;                     // the span is 0: the acquisitions are IQ blocks
  double sweep_time_s = default_sweep_time_s; // the window of a zero-span sweep; the library has no sweep time
  bool armed = false;
  bool spectrum_enabled = false;
  bool spectrum_set = false; // SPECTRUM_SetEnable was called since open: the library's state is known, not assumed
  bool running = false;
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
