#ifndef RFBENCH_API_JSON_HPP
#define RFBENCH_API_JSON_HPP

#include <cstdint>
#include <expected>
#include <string_view>

#include <nlohmann/json.hpp>

#include "rfbench/instrument.hpp"
#include "rfbench/markers.hpp"
#include "rfbench/measurements.hpp"

// The JSON forms of the spectrum.v1 types as the client API writes them: names carry their unit, enumerations are lowercase strings,
// times are decimal strings, and a value the instrument does not know is left out.

namespace rfbench {

/**
 * Names a level unit.
 *
 * @param unit the unit
 *
 * @return its name, e.g. "dbm", or "unknown"
 */
[[nodiscard]] std::string_view name(RfbenchLevelUnit unit) noexcept;

/**
 * Names a calibration state.
 *
 * @param calibration the state
 *
 * @return its name, e.g. "instrument", or "unknown"
 */
[[nodiscard]] std::string_view name(RfbenchCalibration calibration) noexcept;

/**
 * Names a time source.
 *
 * @param source the source
 *
 * @return its name, e.g. "host", or "unknown"
 */
[[nodiscard]] std::string_view name(RfbenchTimeSource source) noexcept;

/**
 * Lists the names of result flags.
 *
 * @param flags RfbenchResultFlags bits
 *
 * @return an array of names such as "overload"
 */
[[nodiscard]] nlohmann::ordered_json flags_json(std::uint32_t flags);

/**
 * Lists the settings of the groups the instrument has.
 *
 * @param settings applied settings
 *
 * @return an object with one entry per setting
 */
[[nodiscard]] nlohmann::ordered_json applied_json(RfbenchSpectrumSettings const &settings);

/**
 * Describes the limits as spectrum.limits returns them.
 *
 * @param limits the limits
 *
 * @return the object
 */
[[nodiscard]] nlohmann::ordered_json limits_json(SpectrumLimits const &limits);

/**
 * Computes the ENBW of a trace.
 *
 * @param trace the trace
 * @param rbw_enbw_ratio the ENBW over the RBW of the instrument's filter, NaN when unknown
 *
 * @return the applied RBW times the ratio, NaN when either is unknown
 */
[[nodiscard]] double enbw_hz(Trace const &trace, double rbw_enbw_ratio);

/**
 * Describes a trace without its levels, as the header of a binary frame has it; negative_levels is true when the trace has them.
 *
 * @param trace the trace
 * @param rbw_enbw_ratio the ENBW over the RBW of the instrument's filter, NaN when unknown; enbw_hz is left out then
 *
 * @return the object
 */
[[nodiscard]] nlohmann::ordered_json trace_header_json(Trace const &trace, double rbw_enbw_ratio);

/**
 * Describes a trace as spectrum.acquire returns it, without markers.
 *
 * @param trace the trace
 * @param rbw_enbw_ratio the ENBW over the RBW of the instrument's filter, NaN when unknown; enbw_hz is left out then
 *
 * @return the object
 */
[[nodiscard]] nlohmann::ordered_json trace_json(Trace const &trace, double rbw_enbw_ratio);

/**
 * Turns the markers parameter of markers.set into markers and checks them.
 *
 * @param markers the JSON array
 *
 * @return the markers, or RFBENCH_ERROR_INVALID_ARGUMENT with a message naming the marker
 */
[[nodiscard]] std::expected<std::vector<Marker>, Error> parse_markers(nlohmann::ordered_json const &markers);

/**
 * Describes marker values as markers.set and a trace return them; what a marker has no value for is left out.
 *
 * @param values the values
 *
 * @return an array with one object per marker
 */
[[nodiscard]] nlohmann::ordered_json markers_json(std::vector<MarkerValue> const &values);

/**
 * Turns the measurements parameter of measurements.set into measurements and checks them.
 *
 * @param measurements the JSON array
 *
 * @return the measurements, or RFBENCH_ERROR_INVALID_ARGUMENT with a message naming the measurement
 */
[[nodiscard]] std::expected<std::vector<Measurement>, Error> parse_measurements(nlohmann::ordered_json const &measurements);

/**
 * Describes measurement values as measurements.set and a trace return them; what a measurement has no value for is left out.
 *
 * @param values the values
 *
 * @return an array with one object per measurement
 */
[[nodiscard]] nlohmann::ordered_json measurements_json(std::vector<MeasurementValue> const &values);

/**
 * Turns the limits parameter of limits.set into limit lines and checks them.
 *
 * @param lines the JSON array
 *
 * @return the lines, or RFBENCH_ERROR_INVALID_ARGUMENT with a message naming the line
 */
[[nodiscard]] std::expected<std::vector<LimitLine>, Error> parse_limits(nlohmann::ordered_json const &lines);

/**
 * Describes limit tests as limits.set and a trace return them.
 *
 * @param values the tests
 *
 * @return an array with one object per line
 */
[[nodiscard]] nlohmann::ordered_json limits_json(std::vector<LimitValue> const &values);

/**
 * Describes peaks as markers.peaks returns them.
 *
 * @param peaks the peaks
 *
 * @return an array with one object per peak
 */
[[nodiscard]] nlohmann::ordered_json peaks_json(std::vector<Peak> const &peaks);

/**
 * Turns the settings of spectrum.configure into a request. Settings left out keep their current values; a value given without its
 * `_auto` switch turns the switch off; start_hz and stop_hz replace center_hz and span_hz.
 *
 * @param settings the JSON object
 * @param current the settings as the instrument has them now
 *
 * @return the request with the bits of the groups to change, or RFBENCH_ERROR_INVALID_ARGUMENT with the group's bit and a message
 * naming the setting
 */
[[nodiscard]] std::expected<RfbenchSpectrumSettings, Error> parse_settings(nlohmann::ordered_json const &settings,
                                                                           RfbenchSpectrumSettings const &current);

/**
 * Describes a device setting as settings.describe lists it; a range or a list the setting does not have is left out.
 *
 * @param descriptor the descriptor
 *
 * @return the object
 */
[[nodiscard]] nlohmann::ordered_json descriptor_json(SettingDescriptor const &descriptor);

/**
 * Writes a device setting's value; a number that is not known (NaN) gives null.
 *
 * @param value the value
 *
 * @return a boolean, an integer, a number or a string
 */
[[nodiscard]] nlohmann::ordered_json value_json(RfbenchValue const &value);

/**
 * Turns the value of settings.set into a value of the setting's type, and checks what the descriptor says: a choice must be one of
 * its choices, and the setting must not be read-only. The range is left to the driver, which knows how it rounds.
 *
 * @param value the JSON value
 * @param descriptor the setting's descriptor
 *
 * @return the value, or RFBENCH_ERROR_INVALID_ARGUMENT with a message naming the setting
 */
[[nodiscard]] std::expected<RfbenchValue, Error> parse_value(nlohmann::ordered_json const &value, SettingDescriptor const &descriptor);

/**
 * Names the first setting of a group, for an error's data.
 *
 * @param field an RfbenchSpectrumField bit
 *
 * @return the name, e.g. "center_hz", or empty for no known group
 */
[[nodiscard]] std::string_view setting_name(std::uint64_t field) noexcept;

/**
 * Writes a signal source's limits as source.limits answers them.
 *
 * @param limits the limits
 *
 * @return frequency_hz and level_dbm
 */
[[nodiscard]] nlohmann::ordered_json source_limits_json(RfbenchSignalSourceLimits const &limits);

/**
 * Writes a signal source's settings as source.configure answers them.
 *
 * @param settings the settings
 *
 * @return frequency_hz, level_dbm and output_on, those the source has
 */
[[nodiscard]] nlohmann::ordered_json source_json(RfbenchSignalSourceSettings const &settings);

/**
 * Reads the settings of source.configure.
 *
 * @param settings any of frequency_hz, level_dbm and output_on
 *
 * @return the request with its fields, or why it is malformed
 */
[[nodiscard]] std::expected<RfbenchSignalSourceSettings, Error> parse_source(nlohmann::ordered_json const &settings);

/**
 * Names a signal source setting, for an error's data.
 *
 * @param field an RfbenchSignalSourceField bit
 *
 * @return the name, e.g. "level_dbm", or empty for none
 */
[[nodiscard]] std::string_view source_setting_name(std::uint64_t field) noexcept;

} // namespace rfbench

#endif
