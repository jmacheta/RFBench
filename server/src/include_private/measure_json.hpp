// What the server reads of measure.set and writes of its result, for the golden file that keeps the web UI in step.
#pragma once

#include <set>
#include <string>

#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"

namespace rfbench::server {

/**
 * Parses a measure.set and records every key the parsers looked up.
 *
 * @param params the request's params
 * @param why the reason when they are refused
 *
 * @return the keys as dotted paths from the request
 */
[[nodiscard]] std::set<std::string> settings_keys_read(nlohmann::json const &params, std::string &why);

/** @return the `measure` header field of a processor's result: {"measure": {...}} */
[[nodiscard]] nlohmann::json measure_result_json(measure::Result const &result);

/** @return the protocol's names of the trace modes, marker kinds and measurements */
[[nodiscard]] nlohmann::json protocol_names();

} // namespace rfbench::server
