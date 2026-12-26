#ifndef RFBENCH_SERVER_MEASURE_REQUESTS_INTERNAL_HPP
#define RFBENCH_SERVER_MEASURE_REQUESTS_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "measure_json.hpp"
#include "server_internal.hpp"

namespace rfbench::server {

// Or why the request is refused.
template <typename T> using Parsed = std::expected<T, std::string>;

constexpr std::int64_t last_trace = measure::trace_limit;

inline constexpr std::array<std::pair<std::string_view, measure::TraceMode>, 6> trace_modes{{
    {"clear_write", measure::TraceMode::clear_write},
    {"average", measure::TraceMode::average},
    {"max_hold", measure::TraceMode::max_hold},
    {"min_hold", measure::TraceMode::min_hold},
    {"view", measure::TraceMode::view},
    {"blank", measure::TraceMode::blank},
}};
inline constexpr std::array<std::pair<std::string_view, measure::MarkerKind>, 8> marker_kinds{{
    {"x", measure::MarkerKind::x},
    {"peak", measure::MarkerKind::peak},
    {"min", measure::MarkerKind::min},
    {"next_peak", measure::MarkerKind::next_peak},
    {"peak_left", measure::MarkerKind::peak_left},
    {"peak_right", measure::MarkerKind::peak_right},
    {"ndb", measure::MarkerKind::ndb},
    {"noise", measure::MarkerKind::noise},
}};
inline constexpr std::array<std::pair<std::string_view, measure::TransducerKind>, 3> transducer_kinds{{
    {"loss", measure::TransducerKind::loss},
    {"gain", measure::TransducerKind::gain},
    {"antenna", measure::TransducerKind::antenna},
}};

/** False for an empty text, trailing characters or a value out of the type's range. */
template <typename Number> bool parse_number(std::string_view text, Number &number) {
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  return error == std::errc{} && end == text.data() + text.size();
}

template <typename Value, std::size_t N>
std::optional<Value> lookup(std::array<std::pair<std::string_view, Value>, N> const &table, std::string_view name) {
  auto const found = std::ranges::find(table, name, &std::pair<std::string_view, Value>::first);
  return found == table.end() ? std::nullopt : std::optional<Value>{found->second};
}

// `otherwise` for a value the table does not hold.
template <typename Value, std::size_t N>
std::string name_of(std::array<std::pair<std::string_view, Value>, N> const &table, Value value, std::string_view otherwise) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(table, value, &std::pair<std::string_view, Value>::second);
  return std::string{found == table.end() ? otherwise : found->first};
}
inline std::string mode_name(measure::TraceMode mode) { return name_of(trace_modes, mode, "clear_write"); }
inline std::string kind_name(measure::MarkerKind kind) { return name_of(marker_kinds, kind, "peak"); }
inline std::string kind_name(measure::TransducerKind kind) { return name_of(transducer_kinds, kind, ""); }

// Where the keys of a measure.set are recorded; null unless the protocol's golden file is being built.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the golden test sets it around one call
inline thread_local std::set<std::string> *seen_keys = nullptr;

// Every parser reads through it, so that the golden file lists each key the server looks up and the web UI's test sees a new
// one.
struct Fields {
  nlohmann::json const &json; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one call
  std::string_view scope;     // the path of the object in the request, "" at the top, else ending in a dot

  void record(char const *key) const {
    if(seen_keys != nullptr) {
      seen_keys->insert(std::string{scope} + key);
    }
  }
  [[nodiscard]] auto find(char const *key) const {
    record(key);
    return json.find(key);
  }
  [[nodiscard]] bool contains(char const *key) const {
    record(key);
    return json.contains(key);
  }
  [[nodiscard]] auto end() const { return json.end(); }
  [[nodiscard]] bool is_object() const { return json.is_object(); }
};

/** `out` stays untouched when the field is absent; false when it is there but of another type. */
inline bool read_string(Fields const &object, char const *key, std::string &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_string()) {
    return false;
  }
  out = found->get<std::string>();
  return true;
}

inline bool read_number(Fields const &object, char const *key, double &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_number()) {
    return false;
  }
  out = found->get<double>();
  return true;
}

inline bool read_bool(Fields const &object, char const *key, bool &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_boolean()) {
    return false;
  }
  out = found->get<bool>();
  return true;
}

// An absent or null field reads as absent.
inline bool read_optional(Fields const &object, char const *key, std::optional<double> &out) {
  auto const found = object.find(key);
  if(found == object.end() || found->is_null()) {
    return true;
  }
  if(!found->is_number()) {
    return false;
  }
  out = found->get<double>();
  return true;
}

// `what` names the object in the refusal.
inline Parsed<void> read_count(Fields const &object, char const *key, std::string const &what, int low, int high, std::uint8_t &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return {};
  }
  std::int64_t const number = found->is_number_integer() ? found->get<std::int64_t>() : -1;
  if(number < low || number > high) {
    return std::unexpected(std::format("{}: {} is not within {}-{}", what, key, low, high));
  }
  out = static_cast<std::uint8_t>(number);
  return {};
}

inline Parsed<void> read_trace_no(Fields const &object, std::string const &what, std::uint8_t &out) {
  return read_count(object, "trace_no", what, 1, last_trace, out);
}

inline device::Bytes to_bytes(std::string const &text) {
  device::Bytes out(text.size());
  for(auto [index, character] : enumerate(text)) {
    out[static_cast<std::size_t>(index)] = static_cast<std::byte>(character);
  }
  return out;
}

inline std::string to_string(device::Bytes const &bytes) {
  std::string out(bytes.size(), '\0');
  for(auto [index, byte] : enumerate(bytes)) {
    out[static_cast<std::size_t>(index)] = static_cast<char>(byte);
  }
  return out;
}

// {"file": {"base64": ...}}
inline nlohmann::json file_reply(std::string const &file) { return nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file)})}}; }

// measure_requests.cpp
[[nodiscard]] Parsed<device::Bytes> file_bytes(nlohmann::json const &params);

// measure_settings.cpp; the stream is the one the request names by `stream`, or nullptr.
[[nodiscard]] device::Stream const *trace_stream(device::Schema const &schema, nlohmann::json const &params);
[[nodiscard]] Parsed<measure::Settings> parse_settings(Fields const &params, std::vector<device::Id> const &channels);
[[nodiscard]] nlohmann::json marker_answer_json(measure::MarkerSpec const &marker);
[[nodiscard]] nlohmann::json fixture_answer_json(measure::FixtureSpec const &fixture);

// measure_files.cpp
[[nodiscard]] Parsed<measure::LimitSpec> parse_limit(Fields const &json);
[[nodiscard]] Parsed<measure::RippleTableSpec> parse_ripple(Fields const &json);
[[nodiscard]] Parsed<measure::TransducerSpec> parse_transducer(Fields const &json);
[[nodiscard]] nlohmann::json file_json(measure::LimitSpec const &line);
[[nodiscard]] nlohmann::json file_json(measure::RippleTableSpec const &table);
[[nodiscard]] nlohmann::json file_json(measure::TransducerSpec const &factor);
[[nodiscard]] std::string file_csv(measure::LimitSpec const &line);
[[nodiscard]] std::string file_csv(measure::RippleTableSpec const &table);
[[nodiscard]] std::string file_csv(measure::TransducerSpec const &factor);

/**
 * JSON or CSV by the first non-blank byte. An entry without an id (a factor: a name) takes the lowest free one, `existing`
 * included.
 */
[[nodiscard]] Parsed<std::vector<measure::LimitSpec>> parse_file(std::string const &text, std::vector<measure::LimitSpec> const &existing);
[[nodiscard]] Parsed<std::vector<measure::RippleTableSpec>> parse_file(std::string const &text,
                                                                       std::vector<measure::RippleTableSpec> const &existing);
[[nodiscard]] Parsed<std::vector<measure::TransducerSpec>> parse_file(std::string const &text, std::vector<measure::TransducerSpec> const &existing);

// measure_header.cpp
[[nodiscard]] nlohmann::json limited_array(std::vector<double> const &values);
[[nodiscard]] nlohmann::json channel_arrays(std::vector<std::vector<double>> const &channels);
[[nodiscard]] nlohmann::json measure_header(measure::Result const &result);
void add_correction(measure::Settings const &settings, std::vector<std::string> const &warnings, nlohmann::json &measure);

// Under the manager mutex.
struct DeviceManager::Impl::MeasureRequest {
  // When a stream without a processor gets one.
  enum class Keep : std::uint8_t {
    always,             // a stream without one gets one
    when_active,        // only when the settings do something
    drop_when_inactive, // as when_active, and settings that do nothing take the processor away
  };
  using Reply = Parsed<nlohmann::json>;

  DeviceEntry &entry;           // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one request
  device::Stream const &stream; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): as above
  nlohmann::json const &params; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): as above
  std::pair<ClientId, device::Id> key;

  // The defaults when the client has no processor yet.
  [[nodiscard]] measure::Settings current() const;
  [[nodiscard]] Parsed<void> store(measure::Settings settings, Keep keep);
  // An entry whose id is held replaces it, the rest append.
  template <typename Spec>
  [[nodiscard]] Reply import_list(std::vector<Spec> measure::Settings::*list, std::string Spec::*id, char const *name, Keep keep);

  // measure_requests.cpp
  [[nodiscard]] Reply set();
  [[nodiscard]] Reply reset();
  [[nodiscard]] Reply limit_import();
  [[nodiscard]] Reply limit_export();
  [[nodiscard]] Reply ripple_import();
  [[nodiscard]] Reply ripple_export();
  [[nodiscard]] Reply transducer_import();
  [[nodiscard]] Reply transducer_export();
  [[nodiscard]] Reply fixture_import();
  [[nodiscard]] Reply extension_auto();
  // measure_memory.cpp
  [[nodiscard]] Reply memory_store();
  [[nodiscard]] Reply memory_clear();
  [[nodiscard]] Reply memory_save();
  [[nodiscard]] Reply memory_load();
};

} // namespace rfbench::server

#endif
