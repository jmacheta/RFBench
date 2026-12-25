// Layer 2 in the server: measure.set and measure.reset keep one measure::Processor per client and stream, the import,
// export and fixture requests change its settings, and the frame fan-out sends a client with settings its own processed
// frame.

#include <algorithm>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

constexpr std::size_t max_limit_file_bytes = 65536;
// A Touchstone file of the 2001 points a fixture holds, at up to 260 bytes a line.
constexpr std::size_t max_fixture_file_bytes = 524288;

/**
 * The device's last frame's x range (first, last), for the span rules of the delay aperture and the ripple bands;
 * nullopt when the device has no frame of the stream yet.
 *
 * @param last_frames the device's last frame per stream
 * @param stream_id the stream's id
 *
 * @return the x range, or nullopt
 */
std::optional<std::pair<double, double>> last_window(std::map<device::Id, std::shared_ptr<device::Frame const>> const &last_frames,
                                                     device::Id const &stream_id) {
  auto const last = last_frames.find(stream_id);
  if(last == last_frames.end() || last->second == nullptr) {
    return std::nullopt;
  }
  device::Frame const &frame = *last->second;
  if(auto const *points = std::get_if<std::vector<double>>(&frame.x.points); points != nullptr) {
    if(points->empty()) {
      return std::nullopt;
    }
    return std::pair{points->front(), points->back()};
  }
  auto const &grid = std::get<device::Grid>(frame.x.points);
  return std::pair{grid.start, grid.stop};
}

/**
 * Whether the stream carries S-parameters: every channel is named by a `vna.parameters` choice's tag values, so its
 * frames are processed with the default settings too and carry the header's group delay.
 *
 * @param schema the device schema
 * @param channels the stream's channel ids
 *
 * @return true for an S-parameter stream
 */
bool s_parameter_stream(device::Schema const &schema, std::vector<device::Id> const &channels) {
  auto const select = std::ranges::find(schema.parameters, std::string_view{"vna.parameters"}, &device::Parameter::tag);
  if(select == schema.parameters.end()) {
    return false;
  }
  std::set<std::string> named;
  for(auto const &choice : select->choices) {
    named.merge(std::set<std::string>{std::from_range, tag_values(choice.tag_value)});
  }
  return !channels.empty() && std::ranges::all_of(channels, [&named](auto const &id) { return named.contains(id); });
}

// The export of one line, table or factor in the request's `format`.
template <typename Spec> Parsed<nlohmann::json> export_file(nlohmann::json const &params, Spec const &spec) {
  std::string format = "json";
  if(!read_string({.json = params, .scope = ""}, "format", format) || (format != "json" && format != "csv")) {
    return std::unexpected("format is not json or csv");
  }
  return file_reply(format == "json" ? file_json(spec).dump() : file_csv(spec));
}

// The export of the line or table the request's `id` names; `what` names the kind in the refusal.
template <typename Spec> Parsed<nlohmann::json> export_by_id(nlohmann::json const &params, std::vector<Spec> const &list, std::string const &what) {
  auto const asked = params.find("id");
  if(asked == params.end() || !asked->is_string()) {
    return std::unexpected("id is not a string");
  }
  auto const id = asked->get<std::string>();
  auto const found = std::ranges::find(list, id, &Spec::id);
  if(found == list.end()) {
    return std::unexpected("the stream has no " + what + " " + id);
  }
  return export_file(params, *found);
}

// The port 1 or 2 of a fixture or an auto extension, which an S-parameter stream alone has.
Parsed<std::uint8_t> s_parameter_port(device::Schema const &schema, device::Stream const &stream, nlohmann::json const &params) {
  double port = 1;
  if(!s_parameter_stream(schema, stream.channels)) {
    return std::unexpected("port extension and fixtures apply only to an S-parameter stream");
  }
  if(!read_number({.json = params, .scope = ""}, "port", port) || (port != 1 && port != 2)) {
    return std::unexpected("port is not 1 or 2");
  }
  return static_cast<std::uint8_t>(port);
}

/**
 * The reason of a failing limit report: the first failing line with its worst margin.
 *
 * @param report the frame's limit results
 *
 * @return the reason text
 */
std::string fail_reason(measure::LimitsReport const &report) {
  for(auto const &line : report.lines) {
    if(line.evaluated && !line.passed) {
      return "limit line " + line.id + (line.name.empty() ? "" : " (" + line.name + ")") + " failed, worst margin " +
             std::format("{:.2f}", line.worst_margin.value_or(0.0)) + " " + (line.unit.starts_with("dB") ? "dB" : line.unit);
    }
  }
  return "a limit line failed";
}

} // namespace

/**
 * The trace stream a layer-2 request names.
 *
 * @param schema the device's schema
 * @param params the request's params
 *
 * @return the stream, or nullptr when the request names none of kind trace
 */
device::Stream const *trace_stream(device::Schema const &schema, nlohmann::json const &params) {
  auto const name = params.find("stream");
  if(name == params.end() || !name->is_string()) {
    return nullptr;
  }
  auto const found = std::ranges::find(schema.streams, name->get<std::string>(), &device::Stream::id);
  return found == schema.streams.end() || found->kind != device::StreamKind::trace ? nullptr : &*found;
}

Parsed<device::Bytes> file_bytes(nlohmann::json const &params) {
  auto const file = params.find("file");
  if(file == params.end()) {
    return std::unexpected("file is missing");
  }
  auto const decoded = device::value_from_json(*file, device::Type::bytes);
  if(!decoded.has_value()) {
    return std::unexpected(decoded.error().message);
  }
  return std::get<device::Bytes>(decoded.value());
}

measure::Settings DeviceManager::Impl::MeasureRequest::current() const {
  auto const held = entry.measures.find(key);
  return held != entry.measures.end() ? held->second.settings() : measure::Settings{};
}

Parsed<void> DeviceManager::Impl::MeasureRequest::store(measure::Settings settings, Keep keep) {
  if(auto why = measure::check(settings, stream.channels, last_window(entry.last_frames, stream.id)); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  bool const active = measure::active(settings);
  if(keep == Keep::drop_when_inactive && !active) {
    entry.measures.erase(key);
  } else if(auto const held = entry.measures.find(key); held != entry.measures.end()) {
    held->second.configure(std::move(settings));
  } else if(keep == Keep::always || active) {
    entry.measures.emplace(key, measure::Processor{std::move(settings)});
  }
  return {};
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::set() {
  auto settings = parse_settings({.json = params, .scope = ""});
  if(!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  measure::chain_markers(*settings); // the peak chain rule
  bool const computed_spectrum = !stream.source.empty() && stream.id.ends_with(".spectrum");
  bool const computed_view = !stream.source.empty() && !stream.id.ends_with(".spectrum");
  bool const s_parameters = s_parameter_stream(entry.cache.schema, stream.channels);
  if(settings->spectrum.has_value() && !computed_spectrum) {
    return std::unexpected("spectrum applies only to a computed spectrum stream");
  }
  if(settings->iq_view.has_value() && !computed_view) {
    return std::unexpected("iq_view applies only to a computed IQ view stream");
  }
  if(!settings->transducers.empty() && s_parameters) {
    return std::unexpected("transducers do not apply to an S-parameter stream");
  }
  if((settings->extension.on || !settings->fixtures.empty()) && !s_parameters) {
    return std::unexpected("port extension and fixtures apply only to an S-parameter stream");
  }
  // The answer carries the effective marker list, the chain rule applied.
  nlohmann::json markers = nlohmann::json::array();
  for(auto const &marker : settings->markers) {
    markers.push_back(marker_answer_json(marker));
  }
  if(auto const stored = store(std::move(*settings), Keep::drop_when_inactive); !stored.has_value()) {
    return std::unexpected(stored.error());
  }
  return nlohmann::json{{"markers", std::move(markers)}};
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::reset() {
  if(auto const held = entry.measures.find(key); held != entry.measures.end()) {
    held->second.reset();
  }
  return nlohmann::json::object();
}

template <typename Spec>
DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::import_list(std::vector<Spec> measure::Settings::*list,
                                                                                            std::string Spec::*id, char const *name, Keep keep) {
  auto const bytes = file_bytes(params);
  if(!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  if(bytes->size() > max_limit_file_bytes) {
    return std::unexpected("the file is too large");
  }
  auto settings = current();
  auto const imported = parse_file(to_string(*bytes), settings.*list);
  if(!imported.has_value()) {
    return std::unexpected(imported.error());
  }
  for(auto const &spec : *imported) {
    auto const same = std::ranges::find(settings.*list, spec.*id, id);
    if(same != (settings.*list).end()) {
      *same = spec; // one whose id is held replaces it
    } else {
      (settings.*list).push_back(spec);
    }
  }
  nlohmann::json echoed = nlohmann::json::array();
  for(auto const &spec : settings.*list) {
    echoed.push_back(file_json(spec));
  }
  if(auto const stored = store(std::move(settings), keep); !stored.has_value()) {
    return std::unexpected(stored.error());
  }
  return nlohmann::json{{name, std::move(echoed)}};
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::limit_import() {
  return import_list(&measure::Settings::limits, &measure::LimitSpec::id, "limits", Keep::always);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::limit_export() {
  return export_by_id(params, current().limits, "limit line");
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::ripple_import() {
  return import_list(&measure::Settings::ripple, &measure::RippleTableSpec::id, "ripple", Keep::always);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::ripple_export() {
  return export_by_id(params, current().ripple, "ripple table");
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::transducer_import() {
  if(s_parameter_stream(entry.cache.schema, stream.channels)) {
    return std::unexpected("transducers do not apply to an S-parameter stream");
  }
  return import_list(&measure::Settings::transducers, &measure::TransducerSpec::name, "transducers", Keep::when_active);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::transducer_export() {
  if(s_parameter_stream(entry.cache.schema, stream.channels)) {
    return std::unexpected("transducers do not apply to an S-parameter stream");
  }
  auto const chain = current().transducers;
  std::string name;
  auto const found =
      read_string({.json = params, .scope = ""}, "name", name) ? std::ranges::find(chain, name, &measure::TransducerSpec::name) : chain.end();
  if(found == chain.end()) {
    return std::unexpected("the stream has no transducer " + name);
  }
  return export_file(params, *found);
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::fixture_import() {
  auto const port = s_parameter_port(entry.cache.schema, stream, params);
  if(!port.has_value()) {
    return std::unexpected(port.error());
  }
  measure::FixtureSpec fixture;
  fixture.port = *port;
  if(!read_string({.json = params, .scope = ""}, "name", fixture.name) || fixture.name.empty()) {
    return std::unexpected("name is not a non-empty string");
  }
  auto const bytes = file_bytes(params);
  if(!bytes.has_value()) {
    return std::unexpected(bytes.error());
  }
  if(bytes->size() > max_fixture_file_bytes) {
    return std::unexpected("the file is too large");
  }
  auto points = measure::parse_s2p(to_string(*bytes));
  if(!points.has_value()) {
    return std::unexpected(points.error());
  }
  fixture.points = std::move(*points);
  auto settings = current();
  auto const same = std::ranges::find_if(
      settings.fixtures, [&fixture](measure::FixtureSpec const &other) { return other.port == fixture.port && other.name == fixture.name; });
  if(same != settings.fixtures.end()) {
    // A new file under a held name replaces the data and keeps the entry's choices.
    same->points = std::move(fixture.points);
  } else {
    settings.fixtures.push_back(std::move(fixture));
  }
  nlohmann::json fixtures = nlohmann::json::array();
  for(auto const &one : settings.fixtures) {
    fixtures.push_back(fixture_answer_json(one));
  }
  if(auto const stored = store(std::move(settings), Keep::always); !stored.has_value()) {
    return std::unexpected(stored.error());
  }
  return nlohmann::json{{"fixtures", std::move(fixtures)}};
}

DeviceManager::Impl::MeasureRequest::Reply DeviceManager::Impl::MeasureRequest::extension_auto() {
  auto const port = s_parameter_port(entry.cache.schema, stream, params);
  if(!port.has_value()) {
    return std::unexpected(port.error());
  }
  auto const last = entry.last_frames.find(stream.id);
  if(last == entry.last_frames.end() || !last->second->complete || last->second->settings_sequence < entry.cache.settings_sequence) {
    return std::unexpected("no frame yet");
  }
  auto const fit = measure::auto_extension(*last->second, *port);
  if(!fit.has_value()) {
    return std::unexpected(fit.error());
  }
  return nlohmann::json{{"delay", fit->extension.delay},
                        {"loss", fit->extension.loss},
                        {"loss_hz", fit->extension.loss_hz},
                        {"dc_loss", fit->extension.dc_loss},
                        {"max_delay", fit->max_delay}};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): method and device are different protocol fields; a wrapper type adds noise
void DeviceManager::Impl::do_measure(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                                     std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  using Handler = MeasureRequest::Reply (MeasureRequest::*)();
  static constexpr std::array<std::pair<std::string_view, Handler>, 14> handlers{{
      {"measure.set", &MeasureRequest::set},
      {"measure.reset", &MeasureRequest::reset},
      {"measure.store", &MeasureRequest::memory_store},
      {"measure.clear", &MeasureRequest::memory_clear},
      {"measure.save", &MeasureRequest::memory_save},
      {"measure.load", &MeasureRequest::memory_load},
      {"measure.limit.import", &MeasureRequest::limit_import},
      {"measure.limit.export", &MeasureRequest::limit_export},
      {"measure.ripple.import", &MeasureRequest::ripple_import},
      {"measure.ripple.export", &MeasureRequest::ripple_export},
      {"measure.transducer.import", &MeasureRequest::transducer_import},
      {"measure.transducer.export", &MeasureRequest::transducer_export},
      {"measure.fixture.import", &MeasureRequest::fixture_import},
      {"measure.extension.auto", &MeasureRequest::extension_auto},
  }};
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    answered = answer(
        who, id,
        [&]() -> Answer {
          auto const found = find_entry(device_id);
          if(!found.has_value()) {
            return std::unexpected(found.error());
          }
          DeviceEntry &entry = **found;
          auto const *const stream = trace_stream(entry.cache.schema, params);
          if(stream == nullptr) {
            return refused("bad_request", "stream names no trace stream of " + device_id);
          }
          MeasureRequest request{.entry = entry, .stream = *stream, .params = params, .key = {client, stream->id}};
          // The dispatch only brings the methods of this table here.
          auto reply = (request.*lookup(handlers, method).value())();
          if(!reply.has_value()) {
            return refused("bad_request", std::move(reply.error()));
          }
          return std::move(*reply);
        }(),
        log);
  }
  write_answer(answered);
}

void DeviceManager::Impl::drop_measures(DeviceEntry &entry, ClientId const &client) {
  std::erase_if(entry.measures, [&client](auto const &held) { return held.first.first == client; });
  std::erase_if(entry.memories, [&client](auto const &held) { return held.first.first == client; });
}

// The client's own processed frame, or null when the frame is not used or the stream neither has a processor nor is an
// S-parameter stream, which gets one at the default settings; the client's memory records the last frame layer 2
// processed for it, before the trace math. `input_extra` carries the frame's `input_warning` header field, merged into
// the `measure` header.
//
// ponytail: processing and encoding per client under the manager mutex; share results of equal settings if many clients
EncodedFrame DeviceManager::Impl::measured_frame(DeviceEntry &entry, ClientId const &client, std::shared_ptr<device::Frame const> const &frame,
                                                 measure::Memory &memory, nlohmann::json const &input_extra) {
  auto held = entry.measures.find(std::pair{client, frame->stream});
  if(held == entry.measures.end()) {
    // An S-parameter stream processes with the default settings too, so its frames carry the header's group delay
    // before the client changes a setting.
    auto const stream = std::ranges::find_if(entry.cache.schema.streams, [&](auto const &one) { return one.id == frame->stream; });
    if(stream == entry.cache.schema.streams.end() || !s_parameter_stream(entry.cache.schema, stream->channels)) {
      memory.last = measure::Memory::Slot{.frame = frame};
      return nullptr;
    }
    held = entry.measures.emplace(std::pair{client, frame->stream}, measure::Processor{measure::Settings{}}).first;
  }
  // A computed stream's frames are read with the schema that has the tags only layer 2 knows.
  auto const stream = std::ranges::find(entry.cache.schema.streams, frame->stream, &device::Stream::id);
  bool const computed = stream != entry.cache.schema.streams.end() && !stream->source.empty();
  device::Schema const &schema = computed ? *entry.cache.spectrum_schema : entry.cache.schema;
  auto const result = held->second.process(frame, schema, entry.cache.settings_sequence, &memory);
  if(!result.has_value()) {
    // A frame layer 2 does not process still goes out corrected: a partial sweep must not show the raw levels.
    auto const corrected = held->second.correct(frame, schema);
    memory.last = measure::Memory::Slot{.frame = corrected.frame};
    if(!corrected.applied) {
      return nullptr;
    }
    nlohmann::json header{{"measure", {{"traces", nlohmann::json::array()}, {"markers", nlohmann::json::array()}}}};
    add_correction(held->second.settings(), corrected.warnings, header["measure"]);
    if(input_extra.is_object()) {
      header.update(input_extra);
    }
    return std::make_shared<std::string const>(device::encode_frame(*corrected.frame, entry.id, header));
  }
  // The stop on fail: a failing frame of a stream that asks for it stops the device's continuous run.
  if(auto const &limits = result->limits; limits.has_value() && !limits->passed && held->second.settings().stop_on_fail) {
    stop_continuous_run(entry, frame->stream, fail_reason(limits.value()));
  }
  // A client whose settings are still the defaults keeps its memory unprocessed: the lazy default processor exists so
  // the header carries the group delay, not to change what a store records.
  bool const configured = !(held->second.settings() == measure::Settings{});
  memory.last = measure::Memory::Slot{
      .frame = held->second.last_processed(), .processed = configured, .places = held->second.last_places(), .delay = result->delay};
  auto header = measure_header(result.value());
  if(result->corrected) {
    add_correction(held->second.settings(), result->correction_warnings, header["measure"]);
  }
  if(input_extra.is_object()) {
    header.update(input_extra);
  }
  return std::make_shared<std::string const>(device::encode_frame(*result->frame, entry.id, header));
}

// The stop on fail of one stream: writes `false` to the parameter tagged `spectrum.continuous`, the way the Stop
// button does, and does nothing when the device carries no writable boolean parameter of it or its value is false.
void DeviceManager::Impl::stop_continuous_run(DeviceEntry &entry, std::string const &stream, std::string const &reason) {
  if(entry.calibrating != nullptr) {
    return; // the frames are the calibration's standards
  }
  auto const parameter =
      std::ranges::find_if(entry.cache.schema.parameters, [](device::Parameter const &one) { return one.tag == "spectrum.continuous"; });
  if(parameter == entry.cache.schema.parameters.end() || parameter->access == device::Access::read || parameter->type != device::Type::boolean) {
    return;
  }
  auto const value = std::ranges::find_if(entry.cache.values, [&](auto const &one) { return one.first == parameter->id; });
  if(value == entry.cache.values.end() || !std::holds_alternative<bool>(value->second) || !std::get<bool>(value->second)) {
    return;
  }
  std::string const id = entry.id;
  device::Values changes;
  changes.emplace_back(parameter->id, device::Value{false});
  entry.runner->write(std::move(changes), [id, stream, reason](device::Result<device::WriteReport> const &result) {
    logging::server_log(result ? device::Level::info : device::Level::warning,
                        (result ? "" : "the write failed: ") + id + " " + stream + ": " + reason);
  });
}

} // namespace rfbench::server
