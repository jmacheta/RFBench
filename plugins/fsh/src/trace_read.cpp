// The pending trace read of the continuous watch of the fsh plugin: the REAL,32 query, its block, the frame, and the
// read finished by acquire or held by read, write and run.

#include "fsh_internal.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;

namespace {

// The reply of `TRAC:DATA? TRACE1` in FORM REAL,32: the `#4` header with its four digits, the levels, the newline.
constexpr std::size_t real32_header_bytes = 6;
constexpr std::size_t real32_data_bytes = 2524;
constexpr std::size_t real32_reply_bytes = real32_header_bytes + real32_data_bytes + 1;

// The bytes the buffer holds once the block the header names plus its newline has arrived: the `#`, the digit count
// the header gives, the count and the trailing newline; nullopt while the header is not readable yet or is no `#`
// with a digit count — a reply whose first two bytes are no header is reported by the parse.
std::optional<std::size_t> real32_block_size(std::string_view bytes) {
  if(bytes.size() < 2 || bytes[0] != '#' || bytes[1] < '0' || bytes[1] > '9') {
    return std::nullopt;
  }
  auto const digits = static_cast<std::size_t>(bytes[1] - '0');
  if(bytes.size() < 2 + digits) {
    return std::nullopt;
  }
  std::size_t count = 0;
  for(std::size_t const digit : iota(std::size_t{2}, 2 + digits)) {
    if(bytes[digit] < '0' || bytes[digit] > '9') {
      return std::nullopt;
    }
    count = (count * 10) + static_cast<std::size_t>(bytes[digit] - '0');
  }
  return count + 3 + digits;
}

// Whether the bytes in hand are a complete block: the header names it and it has arrived, or no block header at all
// (the parse reports that).
bool trace_bytes_complete(std::string const &bytes) {
  if(auto const needed = real32_block_size(bytes); needed.has_value()) {
    return bytes.size() >= *needed; // the block the header names plus its newline has arrived
  }
  return bytes.size() >= 2 && (bytes[0] != '#' || bytes[1] < '0' || bytes[1] > '9');
}

} // namespace

// Writes the trace query and captures what its frame carries. The watch holds FORM REAL,32 across its frames: the
// format is written when the instrument is not already in it, the query on its own every frame.
Result<void> FshDevice::start_trace() {
  if(!real32) {
    if(auto const sent = scpi.write("FORM REAL,32"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    real32 = true;
  }
  if(auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  TraceRead trace_read;
  trace_read.query_time = std::chrono::steady_clock::now();
  trace_read.center_hz = settings.center_hz;
  trace_read.span_hz = settings.span_hz;
  trace_read.sweep_time_s = settings.sweep_time_s;
  trace_read.sequence = sequence;
  trace_read.unit = std::string{unit_label(settings.unit)};
  trace_read.provenance = provenance_now();
  trace = std::move(trace_read);
  return {};
}

// The frame of a finished trace read.
Frame FshDevice::frame_of_trace(TraceRead const &trace_read, std::vector<float> levels, WallTime when) const {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = trace_read.sequence;
  frame.time_start = when;
  frame.time = when;
  if(trace_read.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = trace_read.sweep_time_s, .count = static_cast<std::uint32_t>(trace_points)}, .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = trace_read.center_hz - (trace_read.span_hz / 2),
                                  .stop = trace_read.center_hz + (trace_read.span_hz / 2),
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{"trace[1]"}, .unit = trace_read.unit, .data = std::move(levels)});
  frame.provenance = trace_read.provenance;
  frame.uncalibrated = last_flags.uncalibrated;
  frame.overload = last_flags.overload;
  return frame;
}

// Finishes the pending trace read: reads the block and returns its frame, or nothing when stop() ends the read without
// an error. The empty block `#10\n` and any other complete block that is no 631-point trace are asked again within the
// reply limit; a reply invalid until the limit is a device error, and an abandoned read leaves ASC.
Result<std::optional<Frame>> FshDevice::finish_trace(std::function<std::optional<Result<void>>()> const &stop) {
  if(!trace.has_value()) {
    return std::nullopt; // the callers finish a read they started; there is nothing to finish when there is none
  }
  auto const give_up = [this](Error error) -> Result<std::optional<Frame>> {
    raw_stream->discard_input();
    trace.reset();
    std::ignore = scpi.write("FORM ASC"); // the instrument does not stay in REAL,32
    real32 = false;
    return std::unexpected{std::move(error)};
  };
  for(;;) {
    if(auto const ended = stop(); ended.has_value()) {
      if(!ended->has_value()) {
        return std::unexpected(ended->error());
      }
      return std::nullopt;
    }
    bool const complete = trace_bytes_complete(trace->bytes);
    auto const overdue = std::chrono::steady_clock::now() - trace->query_time >= options.reply_limit;
    if(complete) {
      auto levels = parse_fsh_real32_trace(trace->bytes);
      if(!levels.has_value()) {
        // The empty block `#10` or a short block: the trace is not ready yet; ask again within the limit.
        bool const not_ready = trace->bytes.starts_with('#') && trace->bytes.size() < real32_reply_bytes;
        if(!not_ready) {
          return give_up(levels.error());
        }
        if(overdue) {
          return give_up(late("trace"));
        }
        trace->bytes.clear();
        if(auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) { // the watch holds REAL,32
          return std::unexpected(lift(sent.error()));
        }
        continue;
      }
      auto frame = frame_of_trace(*trace, std::move(*levels), std::chrono::system_clock::now());
      trace.reset();
      return frame; // the instrument stays in REAL,32 for the next frame
    }
    auto const chunk = raw_stream->read_until("\n", slice);
    if(chunk.has_value()) {
      trace->bytes += *chunk;
    } else if(chunk.error().status != transport::Status::timeout) {
      return std::unexpected(lift(chunk.error()));
    } else if(overdue) {
      return give_up(late("reply"));
    }
  }
}

// Finishes the pending trace read in acquire: the frame goes through sink.
Result<void> FshDevice::read_trace(Sink &sink) {
  auto frame = finish_trace([&] { return continuous_stop(sink); });
  if(!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  auto &finished = *frame;
  if(finished.has_value()) {
    sink.frame(std::move(*finished));
  }
  return {};
}

// Finishes the pending trace read in read, write or run: the frame goes to held_frame for the next acquire.
Result<void> FshDevice::hold_trace(Progress &progress) {
  auto frame = finish_trace([&]() -> std::optional<Result<void>> {
    if(auto const ok = stopped(progress); !ok.has_value()) {
      return ok;
    }
    return std::nullopt;
  });
  if(!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  auto &finished = *frame;
  if(finished.has_value()) {
    held_frame = std::move(*finished);
  }
  return {};
}

} // namespace rfbench::plugins::fsh
