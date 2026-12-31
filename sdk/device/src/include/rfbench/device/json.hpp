#ifndef RFBENCH_DEVICE_JSON_HPP
#define RFBENCH_DEVICE_JSON_HPP

#include <chrono>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"

// Serialization of the device model types, as the protocol describes it. The server, the process host and the relay use
// this one codec; of the plugins only the remote one needs it.

namespace rfbench::device {

/** The version of the protocol, which `hello` names. */
inline constexpr int protocol_version = 2;

/**
 * Converts one value into the protocol's JSON: null, boolean, number, string, array of numbers, {"base64": ...} or
 * {"columns", "rows"}; a double reads back as a double, NaN and the infinities as "nan", "inf", "-inf".
 *
 * @param value the value
 *
 * @return the JSON object, array or scalar
 */
[[nodiscard]] nlohmann::json to_json(Value const &value);

/**
 * The text of a message. A device's words may hold any bytes: what is no UTF-8 becomes U+FFFD, where `dump` would throw.
 *
 * @param message the message
 *
 * @return the compact JSON text
 */
[[nodiscard]] std::string json_text(nlohmann::json const &message);

/**
 * Decodes one value as the schema's type says it is: boolean a JSON boolean, integer a JSON integer, real any number or
 * one of the three strings, text and choice a string, the arrays element-wise, bytes the base64 object, table the table
 * object; null is std::monostate for every type.
 *
 * @param json the value as JSON
 * @param type the parameter's type
 *
 * @return the value, or Code::invalid_argument naming the expected and the found JSON type
 */
[[nodiscard]] Result<Value> value_from_json(nlohmann::json const &json, Type type);

/**
 * Decodes one value without a schema type: a number with a fraction or an exponent is a double, one without an int64,
 * an empty array a vector<double>, an array of only integers a vector<int64>, a mixed array a vector<double>; the three
 * strings stay strings.
 *
 * @param json the value as JSON
 *
 * @return the value, or Code::invalid_argument when its form does not say
 */
[[nodiscard]] Result<Value> value_from_json(nlohmann::json const &json);

/**
 * Converts values into a JSON object {id: value}; nlohmann orders the keys, so decoding returns the entries in key order.
 *
 * @param values the values, at most one entry per id
 *
 * @return the object
 */
[[nodiscard]] nlohmann::json to_json(Values const &values);

/**
 * Decodes values by the types of the parameters they belong to; an id the parameters do not hold decodes by its form, as provenance
 * and info do.
 *
 * @param json a JSON object {id: value}
 * @param parameters the parameters that give the types
 *
 * @return the values in key order, or Code::invalid_argument naming the value that does not decode
 */
[[nodiscard]] Result<Values> values_from_json(nlohmann::json const &json, std::span<Parameter const> parameters = {});

/**
 * The JSON of a text from outside: every reader of a file, a client or another program parses with this.
 *
 * @param text the text
 *
 * @return the value; discarded when the text is malformed or nested deeper than any message, so deep that a recursive walk of
 * the value would overflow the stack
 */
[[nodiscard]] nlohmann::json parsed_json(std::string_view text);

/**
 * Converts a schema into JSON: objects with the C++ field names, enums as their names, every field written.
 *
 * @param schema the schema
 *
 * @return the object with device_label, groups, parameters, actions and streams
 */
[[nodiscard]] nlohmann::json to_json(Schema const &schema);

/**
 * Decodes a schema; a missing field is its default.
 *
 * @param json the schema as JSON
 *
 * @return the schema, or Code::invalid_argument on a wrong JSON type or an unknown enum name
 */
[[nodiscard]] Result<Schema> schema_from_json(nlohmann::json const &json);

/**
 * Converts an error into {"code": "<Code name>", "message", "target"}; target is left out when the id is empty.
 *
 * @param error the error
 *
 * @return the object
 */
[[nodiscard]] nlohmann::json to_json(Error const &error);

/**
 * The name of a Code as the protocol spells it ("invalid_argument", "busy", ...).
 *
 * @param code the code
 *
 * @return its name
 */
[[nodiscard]] std::string_view enum_name(Code code);

/**
 * The Code a protocol name spells.
 *
 * @param name the name, as enum_name gives it
 *
 * @return the code, or nothing for another text
 */
[[nodiscard]] std::optional<Code> code_from_name(std::string_view name);

/**
 * The name of an Outcome as the protocol spells it.
 *
 * @param outcome the outcome
 *
 * @return "applied", "coerced" or "rejected"
 */
[[nodiscard]] std::string_view outcome_name(Outcome outcome);

/**
 * The Outcome a protocol name spells.
 *
 * @param name the name, as outcome_name gives it
 *
 * @return the outcome, or nothing for another text
 */
[[nodiscard]] std::optional<Outcome> outcome_from_name(std::string_view name);

/**
 * Formats a time the way the protocol does: ISO 8601 UTC with microseconds.
 *
 * @param time the time on the system clock
 *
 * @return "2026-12-10T10:42:54.123456Z"
 */
[[nodiscard]] std::string format_iso_utc(std::chrono::system_clock::time_point const &time);

/**
 * Reads a time written as format_iso_utc writes it (the fraction is optional).
 *
 * @param text "2026-12-10T10:42:54.123456Z"
 *
 * @return the time, or Code::invalid_argument
 */
[[nodiscard]] Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text);

/**
 * Converts one frame into the protocol's binary message: uint32 little-endian header length, the compact JSON header,
 * 0–3 zero pad bytes, then the channels' float32 little-endian data (complex: re, im). Each channel's data must hold
 * x.count values, or x.count × y.count when the frame carries y; decode_frame refuses a message whose data size does
 * not match.
 *
 * @param frame the frame
 * @param device the device id that goes into the header
 * @param extra an object whose fields are added to the header (layer 2's `measure`), or null for none
 *
 * @return the message bytes
 */
[[nodiscard]] std::string encode_frame(Frame const &frame, std::string_view device, nlohmann::json const &extra = nullptr);

/**
 * Decodes a binary frame message back into its device id and frame.
 *
 * @param bytes the message from encode_frame
 *
 * @return the device id and the frame, or Code::invalid_argument when a length is wrong
 */
[[nodiscard]] Result<std::pair<std::string, Frame>> decode_frame(std::string_view bytes);

} // namespace rfbench::device

#endif
