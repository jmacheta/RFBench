#ifndef RFBENCH_PLUGIN_FSH_PARSE_HPP
#define RFBENCH_PLUGIN_FSH_PARSE_HPP

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

// The replies of the FSH taken apart; for the plugin, its tests and fuzzers.

namespace rfbench::plugins::fsh {

// The 27 values of the settings query, in the order.
struct FshSettings {
  double center_hz = 0;
  double span_hz = 0;
  double rbw_hz = 0;
  bool rbw_auto = false;
  double vbw_hz = 0;
  bool vbw_auto = false;
  std::string detector;   // APE, POS, NEG, SAMP or RMS
  std::string trace_mode; // WRIT, MAXH, MINH or AVER
  std::int64_t sweep_count = 1;
  double ref_level = 0; // in the selected unit (DBM, DBUV, …)
  double ref_level_offset_db = 0;
  double display_range_db = 0;
  double attenuation_db = 0;
  bool attenuation_auto = false;
  bool preamp = false;
  double sweep_time_s = 0;
  bool sweep_time_auto = false;
  std::string trigger_source; // IMM, EXT, INT or VID
  std::string trigger_slope;  // POS or NEG
  double impedance_ohm = 0;
  std::string reference;        // INT or EXT
  std::string unit;             // the level unit, the manual's spelling
  double freq_offset_hz = 0;    // field 23, the frequency offset the window replies carry
  double ref_position_pct = 0;  // field 24, the display reference position in %, whole numbers
  std::string y_scale;          // field 25, LOG or LIN
  double trigger_level_pct = 0; // field 26, the video trigger level in % of the reference level
  double center_step_hz = 0;    // field 27, the center step in Hz
};

// What the questionable-status replies of a sweep say.
struct FshFlags {
  bool uncalibrated = false;
  bool overload = false;
};

// A `REAL,32` trace: the `#4` header with its four digits, the levels, the newline.
inline constexpr std::size_t real32_header_bytes = 6;
inline constexpr std::size_t real32_data_bytes = 2524;
inline constexpr std::size_t real32_reply_bytes = real32_header_bytes + real32_data_bytes + 1;

// The 11 values of the network analyzer settings query, in the order.
struct FshNanSettings {
  double center_hz = 0;          // field 1
  double span_hz = 0;            // field 2
  double if_bandwidth_hz = 0;    // field 3
  double sweep_time_s = 0;       // field 4
  bool sweep_time_auto = false;  // field 5
  std::int64_t sweep_count = 1;  // field 6
  std::string trace_mode;        // field 7: WRIT, MAXH, MINH or AVER
  std::string s_parameter;       // field 8: S11, S21, S12 or S22
  double tg_level_dbm = 0;       // field 9: the tracking generator's level
  bool user_calibration = false; // field 10
};

// What the network analyzer's status poll reads in one line: the two flags and the eleven settings fields.
struct FshNanPoll {
  FshFlags flags;
  FshNanSettings settings;
};

// The GPS state line: the receiver, the connection and the frequency correction.
struct FshGpsState {
  bool receiver = false;
  bool connected = false;
  double correction = 0;
};

// The position line: the fix and what it carries. While no fix is valid the coordinates and the satellite count hold
// nothing and `fix` is `none`; the coordinates are in decimal degrees.
struct FshGpsPosition {
  bool valid = false;
  std::optional<double> latitude;
  std::optional<double> longitude;
  std::optional<double> altitude;
  std::optional<std::int64_t> satellites;
  std::string fix = "none";
};

// One file of the transducer catalog of `MMEM:CAT?` in `\Public\Transducers`: the name and the extension, `pritrd` for
// a primary factor, `sectrd` for a secondary, `isotrd` for an isotropic one.
struct FshTransducerFile {
  std::string name;
  std::string extension;
};

/**
 * Tells whether an `*IDN?` reply is that of an FSH4, FSH8, FSH13 or FSH20.
 *
 * @param reply the reply without its terminator
 *
 * @return true for four comma-separated parts, `Rohde&Schwarz` and one of the four models
 */
[[nodiscard]] bool is_fsh_idn(std::string_view reply);

/**
 * Takes the reply of the settings query apart.
 *
 * @param reply the 27 values separated by `;`
 *
 * @return the settings, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshSettings> parse_fsh_settings(std::string_view reply);

/**
 * Takes the reply of the network analyzer settings query apart.
 *
 * @param reply the 11 values separated by `;`
 *
 * @return the settings, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshNanSettings> parse_fsh_nan_settings(std::string_view reply);

/**
 * Takes the reply of the network analyzer's status poll apart.
 *
 * @param reply the two status flags and the eleven settings fields of the network analyzer settings query, separated by `;`
 *
 * @return the flags and the settings, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshNanPoll> parse_fsh_nan_poll(std::string_view reply);

/**
 * Takes the reply of the GPS state line apart.
 *
 * @param reply the receiver state, the connection and the correction factor, separated by `;`
 *
 * @return the state, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshGpsState> parse_fsh_gps_state(std::string_view reply);

/**
 * Takes the reply of the position line apart: the validity, the two coordinates in degrees-minutes-seconds, the
 * altitude, the satellite count and the quality, separated by `;`.
 *
 * @param reply the six values, the coordinates as `<sign><degrees>,<minutes>,<seconds>` with the sign optional
 *
 * @return the position — the fix `none` and no coordinate while `VAL?` is `0`, else the fix's choice id and the
 *         values — or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<FshGpsPosition> parse_fsh_gps_position(std::string_view reply);

/**
 * Reads the flags of the reply to `STAT:QUES?;:STAT:QUES:POW?`.
 *
 * @param reply two integers separated by `;`
 *
 * @return uncalibrated (bit 10 or 4 of the first) and overload (bit 2 of the second), or Code::device_error
 */
[[nodiscard]] device::Result<FshFlags> fsh_flags(std::string_view reply);

/**
 * Reads the reply of `TRAC:DATA? TRACE1`.
 *
 * @param reply comma-separated levels in the selected unit
 *
 * @return the 631 levels, or Code::device_error when there are other numbers
 */
[[nodiscard]] device::Result<std::vector<float>> parse_fsh_trace(std::string_view reply);

/**
 * Reads the reply of `TRAC:DATA? TRACE1` in `FORM REAL,32`: an IEEE definite-length block.
 *
 * @param reply `#4`, four digits naming 2524 bytes, the 631 levels as float32 little endian, `\n`
 *
 * @return the 631 levels, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<std::vector<float>> parse_fsh_real32_trace(std::string_view reply);

/**
 * Reads the reply of `SYST:POW:STAT?`.
 *
 * @param reply the charge in percent, 99.1e+36 without a battery
 *
 * @return the percent, nothing when there is no battery, or Code::device_error for a number outside 0-100
 */
[[nodiscard]] device::Result<std::optional<double>> parse_fsh_charge(std::string_view reply);

/**
 * Takes the reply of `MMEM:CAT?` in the transducer directory apart: the two disk numbers, then name, extension,
 * size, date and time per file.
 *
 * @param reply one line, the fields separated by `,`
 *
 * @return the files, or Code::device_error naming the reply
 */
[[nodiscard]] device::Result<std::vector<FshTransducerFile>> parse_fsh_transducer_catalog(std::string_view reply);

} // namespace rfbench::plugins::fsh

#endif
