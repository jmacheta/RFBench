#ifndef RFBENCH_PLUGIN_RSA_CHOICES_HPP
#define RFBENCH_PLUGIN_RSA_CHOICES_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "rfbench/plugins/rsa/rsa_api.hpp"

namespace rfbench::plugins::rsa {

namespace v = vendor;

// `value` is the vendor's; tag_value is "" where the table carries none.
struct Named {
  char const *id;
  char const *label;
  int value;
  char const *tag_value = "";
};

// In schema order.
constexpr std::array<Named, 6> windows = {{{.id = "kaiser", .label = "Kaiser", .value = v::SpectrumWindow_Kaiser},
                                           {.id = "mil_6db", .label = "MIL 6 dB", .value = v::SpectrumWindow_Mil6dB},
                                           {.id = "blackman_harris", .label = "Blackman-Harris", .value = v::SpectrumWindow_BlackmanHarris},
                                           {.id = "rectangle", .label = "Rectangle", .value = v::SpectrumWindow_Rectangle},
                                           {.id = "flat_top", .label = "Flat top", .value = v::SpectrumWindow_FlatTop},
                                           {.id = "hann", .label = "Hann", .value = v::SpectrumWindow_Hann}}};
constexpr std::array<Named, 4> detectors = {
    {{.id = "peak", .label = "Positive peak", .value = v::SpectrumDetector_PosPeak, .tag_value = "peak"},
     {.id = "neg_peak", .label = "Negative peak", .value = v::SpectrumDetector_NegPeak, .tag_value = "neg_peak"},
     {.id = "rms", .label = "RMS", .value = v::SpectrumDetector_AverageVRMS, .tag_value = "rms"},
     {.id = "sample", .label = "Sample", .value = v::SpectrumDetector_Sample, .tag_value = "sample"}}};
// An id that is no shared tag_value carries `vendor:`.
constexpr std::array<Named, 2> trigger_modes = {{{.id = "auto", .label = "Auto", .value = v::freeRun, .tag_value = "auto"},
                                                 {.id = "normal", .label = "Normal", .value = v::triggered, .tag_value = "normal"}}};
constexpr std::array<Named, 2> trigger_sources = {
    {{.id = "external", .label = "External", .value = v::TriggerSourceExternal, .tag_value = "external"},
     {.id = "video", .label = "Video (IF power)", .value = v::TriggerSourceIFPowerLevel, .tag_value = "video"}}};
constexpr std::array<Named, 3> trigger_transitions = {
    {{.id = "rising", .label = "Rising", .value = v::TriggerTransitionLH, .tag_value = "rising"},
     {.id = "falling", .label = "Falling", .value = v::TriggerTransitionHL, .tag_value = "falling"},
     {.id = "either", .label = "Either", .value = v::TriggerTransitionEither, .tag_value = "vendor:either"}}};

// id, label and tag_value are the unit symbol.
constexpr std::array<Named, 5> units = {{{.id = "dBm", .label = "dBm", .value = v::SpectrumVerticalUnit_dBm, .tag_value = "dBm"},
                                         {.id = "W", .label = "W", .value = v::SpectrumVerticalUnit_Watt, .tag_value = "W"},
                                         {.id = "V", .label = "V", .value = v::SpectrumVerticalUnit_Volt, .tag_value = "V"},
                                         {.id = "A", .label = "A", .value = v::SpectrumVerticalUnit_Amp, .tag_value = "A"},
                                         {.id = "dBmV", .label = "dBmV", .value = v::SpectrumVerticalUnit_dBmV, .tag_value = "dBmV"}}};

// A tag_value that is no shared id carries `vendor:`.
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
// `none` until a GGA sentence reports a fix quality above 0; the value is the NMEA quality.
constexpr std::array<Named, 9> position_fixes = {{{.id = "none", .label = "No fix", .value = 0, .tag_value = "none"},
                                                  {.id = "gps", .label = "GPS", .value = 1, .tag_value = "vendor:gps"},
                                                  {.id = "dgps", .label = "DGPS", .value = 2, .tag_value = "vendor:dgps"},
                                                  {.id = "pps", .label = "PPS", .value = 3, .tag_value = "vendor:pps"},
                                                  {.id = "rtk", .label = "RTK", .value = 4, .tag_value = "vendor:rtk"},
                                                  {.id = "float_rtk", .label = "Float RTK", .value = 5, .tag_value = "vendor:float_rtk"},
                                                  {.id = "estimated", .label = "Estimated", .value = 6, .tag_value = "vendor:estimated"},
                                                  {.id = "manual", .label = "Manual", .value = 7, .tag_value = "vendor:manual"},
                                                  {.id = "simulation", .label = "Simulation", .value = 8, .tag_value = "vendor:simulation"}}};

// nullptr when the table holds no such id.
inline Named const *find_named(std::span<Named const> table, std::string_view id) {
  auto const found = std::ranges::find_if(table, [id](Named const &named) { return id == named.id; });
  return found == table.end() ? nullptr : &*found;
}

// "" when the table holds no such value.
template <std::size_t Count> std::string name_of(std::array<Named, Count> const &table, int value) {
  for(Named const &named : table) {
    if(named.value == value) {
      return named.id;
    }
  }
  return {};
}

} // namespace rfbench::plugins::rsa

#endif
