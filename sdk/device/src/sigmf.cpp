// Reading SigMF recordings: the metadata parser, the names that may be used as files and the directory listing.

#include "rfbench/device/sigmf.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <system_error>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

constexpr std::size_t max_name_length = 200;
// Above any receiver; a larger rate is a damaged file.
constexpr double max_rate = 1e11;
// Below any receiver; the duration of a block at a smaller rate overflows a clock.
constexpr double min_rate = 1;
// Sample indices stay exact as doubles.
constexpr std::uint64_t max_index = std::uint64_t{1} << 53U;

std::unexpected<Error> refused(std::string why) {
  return std::unexpected(Error{.code = Code::invalid_argument, .message = std::move(why), .id = ""});
}

// The member of an object, or null.
nlohmann::json const *member(nlohmann::json const &object, char const *key) {
  auto const found = object.find(key);
  return found == object.end() ? nullptr : &*found;
}

std::string text_of(nlohmann::json const &object, char const *key) {
  auto const *const value = member(object, key);
  return value != nullptr && value->is_string() ? value->get<std::string>() : std::string{};
}

// A finite number, `without` when the member is absent, NaN when it is no such number.
double number_of(nlohmann::json const &object, char const *key, double without) {
  auto const *const value = member(object, key);
  if(value == nullptr) {
    return without;
  }
  return value->is_number() && std::isfinite(value->get<double>()) ? value->get<double>() : std::nan("");
}

// A sample count, `without` when the member is absent, nothing when it is no such count.
std::optional<std::uint64_t> index_of(nlohmann::json const &object, char const *key, std::uint64_t without) {
  auto const *const value = member(object, key);
  if(value == nullptr) {
    return without;
  }
  if(!value->is_number_unsigned() || value->get<std::uint64_t>() > max_index) {
    return std::nullopt;
  }
  return value->get<std::uint64_t>();
}

// Why the global object describes data this reader cannot take, or nothing.
std::optional<std::string> unsupported(nlohmann::json const &global) {
  std::string const datatype = text_of(global, "core:datatype");
  if(sigmf_sample_bytes(datatype) == 0) {
    return "datatype " + (datatype.empty() ? std::string{"missing"} : datatype) + " is not supported (cf32_le, ci16_le, ci8, cu8)";
  }
  auto const channels = index_of(global, "core:num_channels", 1);
  if(!channels.has_value() || *channels < 1 || *channels > sigmf_max_channels) {
    return "core:num_channels is not a number of channels from 1 to " + std::to_string(sigmf_max_channels);
  }
  for(char const *key : {"core:dataset", "core:trailing_bytes", "core:metadata_only"}) {
    auto const *const value = member(global, key);
    if(value != nullptr && *value != 0 && *value != false) {
      return std::string{key} + " is not supported";
    }
  }
  return std::nullopt;
}

// What rfbench:channels calls each channel.
std::vector<std::string> labels_of(nlohmann::json const &global, std::size_t channels) {
  std::vector<std::string> labels(channels);
  if(auto const *const list = member(global, "rfbench:channels"); list != nullptr && list->is_array()) {
    for(std::size_t index = 0; index < std::min(channels, list->size()); ++index) {
      if((*list)[index].is_object()) {
        labels[index] = text_of((*list)[index], "label");
      }
    }
  }
  return labels;
}

bool usable_rate(double rate) { return rate >= min_rate && rate <= max_rate; }

// One entry of `captures`, after the one `before` it; `rate` is the global sample rate.
Result<SigmfSegment> parse_capture(nlohmann::json const &capture, SigmfSegment const *before, double rate) {
  if(!capture.is_object()) {
    return refused("a capture is not an object");
  }
  if(number_of(capture, "core:header_bytes", 0) != 0) {
    return refused("core:header_bytes is not supported");
  }
  auto const start = index_of(capture, "core:sample_start", 0);
  if(!start.has_value()) {
    return refused("a capture's core:sample_start is no sample index");
  }
  if(before != nullptr && *start < before->sample_start) {
    return refused("the captures are not in sample order");
  }
  std::uint64_t const step = before == nullptr ? 0 : *start - before->sample_start;
  auto const global_index = index_of(capture, "core:global_index", before == nullptr ? *start : before->global_index + step);
  if(!global_index.has_value()) {
    return refused("a capture's core:global_index is no sample index");
  }
  SigmfSegment segment{.sample_start = *start,
                       .global_index = *global_index,
                       .center = number_of(capture, "core:frequency", before == nullptr ? 0 : before->center),
                       .rate = number_of(capture, "rfbench:sample_rate", rate),
                       .datetime = text_of(capture, "core:datetime"),
                       .gap = before != nullptr && *global_index > before->global_index + step};
  if(auto const *const gap = member(capture, "rfbench:gap"); gap != nullptr && *gap == true) {
    segment.gap = true;
  }
  if(!std::isfinite(segment.center) || !usable_rate(segment.rate)) {
    return refused("a capture has no usable frequency or sample rate (core:sample_rate)");
  }
  return segment;
}

} // namespace

std::size_t sigmf_sample_bytes(std::string_view datatype) {
  if(datatype == "cf32_le") {
    return 8;
  }
  if(datatype == "ci16_le") {
    return 4;
  }
  return datatype == "ci8" || datatype == "cu8" ? 2 : 0;
}

bool is_safe_file_name(std::string_view name) {
  bool const plain = !name.empty() && name.size() <= max_name_length && name.front() != '.' && std::ranges::none_of(name, [](char character) {
    return character == '/' || character == '\\' || character == ':' || static_cast<unsigned char>(character) < ' ';
  });
  // A name travels in JSON, which takes UTF-8 only.
  return plain && nlohmann::json::accept('"' + std::string{name} + '"');
}

std::filesystem::path recording_path(std::filesystem::path const &directory, std::string_view name, std::string_view extension) {
  std::u8string file{name.begin(), name.end()};
  file.append(extension.begin(), extension.end());
  return directory / file;
}

std::string recording_address(std::string_view name) {
  std::string address = "file:";
  for(char const character : name) {
    if(character == '?') {
      address += "%3F";
    } else if(character == '&') {
      address += "%26";
    } else if(character == '=') {
      address += "%3D";
    } else if(character == '%') {
      address += "%25";
    } else {
      address += character;
    }
  }
  return address;
}

Result<SigmfMeta> parse_sigmf_meta(std::string_view text) {
  if(text.size() > sigmf_max_meta_bytes || nested_too_deep(text)) {
    return refused("the metadata is too large or nested too deeply");
  }
  auto const json = nlohmann::json::parse(text, nullptr, false);
  auto const *const global = json.is_object() ? member(json, "global") : nullptr;
  if(global == nullptr || !global->is_object()) {
    return refused("the metadata is not SigMF JSON with a global object");
  }
  if(auto const why = unsupported(*global); why.has_value()) {
    return refused(*why);
  }
  SigmfMeta meta{.datatype = text_of(*global, "core:datatype"), .hardware = text_of(*global, "core:hw"), .captures = {}};
  meta.channels = static_cast<std::size_t>(index_of(*global, "core:num_channels", 1).value_or(1)); // unsupported() checked it
  meta.labels = labels_of(*global, meta.channels);
  if(auto const *const complete = member(*global, "rfbench:complete"); complete != nullptr && *complete == false) {
    meta.complete = false;
  }
  double const rate = number_of(*global, "core:sample_rate", 0);
  auto const *const captures = member(json, "captures");
  nlohmann::json const none = nlohmann::json::array();
  auto const &list = captures != nullptr && captures->is_array() ? *captures : none;
  for(auto const &capture : list) {
    auto segment = parse_capture(capture, meta.captures.empty() ? nullptr : &meta.captures.back(), rate);
    if(!segment.has_value()) {
      return std::unexpected(segment.error());
    }
    meta.captures.push_back(std::move(*segment));
  }
  if(meta.captures.empty()) {
    if(!usable_rate(rate)) {
      return refused("there is no usable core:sample_rate");
    }
    meta.captures.push_back(SigmfSegment{.rate = rate});
  }
  meta.captures.front().sample_start = 0; // samples before the first capture belong to it
  return meta;
}

Result<SigmfRecording> read_recording(std::filesystem::path const &directory, std::string_view name) {
  if(!is_safe_file_name(name)) {
    return refused("not a recording name");
  }
  SigmfRecording recording;
  recording.data = recording_path(directory, name, sigmf_data_extension);
  recording.meta = recording_path(directory, name, sigmf_meta_extension);
  std::error_code failed;
  if(!std::filesystem::is_regular_file(recording.data, failed)) {
    return refused("the data file is missing");
  }
  auto const data_bytes = std::filesystem::file_size(recording.data, failed);
  // Read to its end, whatever its size was a moment ago: a running recorder replaces the file.
  // On Windows it cannot be opened in the moment of the replacement: a few more tries.
  std::ifstream file{recording.meta, std::ios::binary};
  for(int tries = 0; !file.is_open() && tries < 10; ++tries) {
    std::this_thread::sleep_for(std::chrono::milliseconds{2});
    file.open(recording.meta, std::ios::binary);
  }
  std::string text;
  std::vector<char> part(std::size_t{64} << 10U);
  while(file.good() && text.size() <= sigmf_max_meta_bytes) {
    file.read(part.data(), static_cast<std::streamsize>(part.size()));
    text.append(part.data(), static_cast<std::size_t>(file.gcount()));
  }
  if(!file.is_open() || text.size() > sigmf_max_meta_bytes) {
    return refused("the metadata file is missing or too large");
  }
  if(failed || file.bad()) {
    return std::unexpected(Error{.code = Code::io_error, .message = "the recording cannot be read", .id = ""});
  }
  auto parsed = parse_sigmf_meta(text);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  recording.info = std::move(*parsed);
  // Parsed, so never 0.
  auto const instant = std::max<std::size_t>(sigmf_sample_bytes(recording.info.datatype) * recording.info.channels, 1);
  // A recorder that died may have left a part of the last sample; anything else of the wrong length is damaged.
  if(recording.info.channels > 1 && recording.info.complete && data_bytes % instant != 0) {
    return refused("the data file does not hold whole samples of " + std::to_string(recording.info.channels) + " channels");
  }
  recording.samples = data_bytes / instant;
  recording.bytes = data_bytes + text.size();
  return recording;
}

std::vector<std::string> list_recordings(std::filesystem::path const &directory) {
  std::vector<std::string> names;
  std::error_code failed;
  for(std::filesystem::directory_iterator entry{directory, failed}, end; !failed && entry != end; entry.increment(failed)) {
    auto const &path = entry->path();
    std::u8string const stem = path.stem().u8string();
    std::string name{stem.begin(), stem.end()};
    if(path.extension() == sigmf_meta_extension && is_safe_file_name(name)) {
      names.push_back(std::move(name));
    }
  }
  std::ranges::sort(names);
  return names;
}

} // namespace rfbench::device
