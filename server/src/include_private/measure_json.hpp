// For the golden file that keeps the web UI in step.
#pragma once

#include <set>
#include <string>

#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"

namespace rfbench::server {

/** The keys the parsers looked up, as dotted paths; `why` is the reason when the params are refused. */
[[nodiscard]] std::set<std::string> settings_keys_read(nlohmann::json const &params, std::string &why);

/** {"measure": {...}} */
[[nodiscard]] nlohmann::json measure_result_json(measure::Result const &result);

/** Trace modes, marker kinds and measurements. */
[[nodiscard]] nlohmann::json protocol_names();

/** The answer to `measure.methods`. */
[[nodiscard]] nlohmann::json methods_json();

/** The tables of a run profile's form, by id. */
[[nodiscard]] nlohmann::json run_fields_json();

} // namespace rfbench::server
