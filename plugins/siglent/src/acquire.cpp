#include "siglent_internal.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <format>
#include <limits>
#include <thread>
#include <tuple>

#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

constexpr auto longest_sleep = std::chrono::milliseconds(20);
constexpr double almost = 0.99;            // progress before the end is known
constexpr double overrun = 3.0;            // so often its expected time a sweep may take
constexpr double unknown = std::numeric_limits<double>::quiet_NaN();

} // namespace

Result<void> SiglentDevice::acquire(Sink &sink) {
  ProgressScope const running{current, sink};
  for(;;) {
    if(auto const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::idle) {
        release();
      }
      return ended_by(stop);
    }
    auto stepped = pending.has_value() ? step_sweep(sink) : idle_step(sink);
    if(!stepped.has_value()) {
      abort_sweep(); // the late reply of *OPC? must not answer the next question
      return stepped;
    }
  }
}

Result<void> SiglentDevice::idle_step(Sink &sink) {
  if(look_due || std::chrono::steady_clock::now() - last_look >= options.status_interval) {
    look_due = false;
    if(auto looked = look_for_changes(sink); !looked.has_value()) {
      return looked;
    }
  } else if(news_due) {
    tell(sink);
  }
  if(continuous || armed) {
    return start_sweep();
  }
  std::this_thread::sleep_for(longest_sleep);
  return {};
}

/** Settings changed on the front panel. */
Result<void> SiglentDevice::look_for_changes(Sink &sink) {
  if(auto done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
    return done;
  }
  last_look = std::chrono::steady_clock::now();
  tell(sink);
  return {};
}

void SiglentDevice::tell(Sink &sink) {
  news_due = false;
  auto news = take_news();
  if(!news.values.empty()) {
    sink.changed(std::move(news.values), sequence);
  }
  if(news.schema) {
    sink.schema_changed();
  }
}

double SiglentDevice::expected_seconds() const {
  bool const waits = held_text(held, "trigger.source") != "free_run";
  return measures_network() || waits ? unknown : held_number(held, "sweep_time", unknown) * std::max(1.0, held_number(held, "sweep.count", 1));
}

/** For the end, when the trace is put back: its parameter and its format, ahead of what is noted already. */
Result<void> SiglentDevice::note_trace(std::size_t number) {
  auto const parameter = ask(std::format("CALC:PAR{}:DEF?", number));
  auto const format =
      parameter.has_value() ? send(std::format("CALC:PAR{}:SEL", number)).and_then([this] { return ask("CALC:FORM?"); }) : parameter;
  if(!format.has_value()) {
    return std::unexpected(format.error());
  }
  put_back.insert(put_back.begin(), {std::format("CALC:PAR{}:DEF {}", number, *parameter), std::format("CALC:PAR{}:SEL", number),
                                     "CALC:FORM " + *format});
  return {};
}

/** The number of traces goes back last; the traces that are shown are noted. */
Result<void> SiglentDevice::note_parameters() {
  auto const reply = try_ask("CALC:PAR:COUN?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  shown_parameters = static_cast<std::size_t>(std::clamp(parse_number(reply->value_or("")).value_or(1), 1.0, static_cast<double>(max_traces)));
  put_back = {std::format("CALC:PAR:COUN {}", shown_parameters)};
  noted_parameters = 0;
  return {};
}

/** Its traces hold what its screen shows, so one of them shows each parameter as real and imaginary part. */
Result<void> SiglentDevice::show_parameters() {
  auto const wanted = channels();
  if(put_back.empty()) {
    if(auto noted = note_parameters(); !noted.has_value()) {
      return noted;
    }
  }
  if(wanted.size() > shown_parameters) {
    if(auto sent = send(std::format("CALC:PAR:COUN {}", wanted.size())); !sent.has_value()) {
      return sent;
    }
    shown_parameters = wanted.size();
  }
  // a trace the screen did not show can be asked only now, with the count raised
  while(noted_parameters < wanted.size()) {
    if(auto noted = note_trace(noted_parameters + 1); !noted.has_value()) {
      return noted;
    }
    ++noted_parameters;
  }
  for(auto const &[index, channel] : enumerate(wanted)) {
    for(auto const &command : {std::format("CALC:PAR{}:DEF {}", index + 1, channel == "s11" ? "S11" : "S21"),
                               std::format("CALC:PAR{}:SEL", index + 1), std::string{"CALC:FORM SCOM"}}) {
      if(auto sent = send(command); !sent.has_value()) {
        return sent;
      }
    }
  }
  return {};
}

Result<void> SiglentDevice::start_sweep() {
  auto prepared = send("INIT:CONT OFF").and_then([this] {
    taken = true;            // from here on it is put back
    return send("FORM ASC"); // the end of a continuous sweep cannot be waited for
  });
  if(prepared.has_value() && measures_network()) {
    prepared = show_parameters();
  } else if(prepared.has_value() && held_text(held, "trace[1].mode") == trace_off) {
    if(auto const reason = apply("trace[1].mode", Value{std::string{"clear_write"}}); reason.has_value()) {
      prepared = fail(Code::device_error, *reason, "trace[1].mode");
    }
    look_due = true;
  }
  if(!prepared.has_value()) {
    return prepared;
  }
  if(auto const sent = scpi.write("INIT").and_then([this] { return scpi.write("*OPC?"); }); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  pending = Pending{.start = std::chrono::steady_clock::now(),
                    .wall_start = std::chrono::system_clock::now(),
                    .sequence = sequence,
                    .expected_s = expected_seconds(),
                    .single = std::exchange(armed, false)};
  return {};
}

Result<void> SiglentDevice::step_sweep(Sink &sink) {
  if(!pending.has_value()) {
    return {};
  }
  Pending const sweep = *pending;
  auto const ended = scpi.read_reply(options.poll_interval);
  if(ended.has_value()) {
    pending.reset();
    if(auto const checked = unsettle_on_timeout(scpi.check_errors()); !checked.has_value()) {
      armed = armed || sweep.single;
      return std::unexpected(to_device_error(checked.error()));
    }
    auto frame = swept_frame(sweep);
    if(!frame.has_value()) {
      armed = armed || sweep.single;
      return std::unexpected(frame.error());
    }
    if(!frame->has_value()) {
      armed = armed || sweep.single;
      look_due = true;
      return {};
    }
    sink.frame(**std::move(frame));
    return {};
  }
  if(ended.error().status == transport::Status::aborted) {
    return {}; // acquire sees the stop
  }
  if(ended.error().status != transport::Status::timeout) {
    return std::unexpected(to_device_error(ended.error()));
  }
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - sweep.start).count();
  bool const waits = !measures_network() && held_text(held, "trigger.source") != "free_run";
  // a lost reply of *OPC? would leave it sweeping for ever
  double const limit_s = measures_network()
                             ? std::chrono::duration<double>(options.network_limit).count()
                             : (sweep.expected_s * overrun) + std::chrono::duration<double>(options.reply_limit).count();
  if(!waits && elapsed_s > limit_s) { // false for an unknown sweep time
    abort_sweep();
    return fail(Code::timeout, "the sweep did not end");
  }
  sink.report(sweep.expected_s > 0 ? std::min(almost, elapsed_s / sweep.expected_s) : unknown, waits ? "waiting for trigger" : "sweeping");
  return {};
}

/** A single sweep starts again; a continuous one does anyway. */
void SiglentDevice::abort_sweep() {
  if(pending.has_value()) {
    std::ignore = scpi.write("ABOR");
    unsettled = true;
    armed = armed || pending->single;
    pending.reset();
  }
}

/** Leaves the instrument sweeping as it was found. */
void SiglentDevice::release() {
  abort_sweep();
  for(auto const &command : std::exchange(put_back, {})) {
    std::ignore = scpi.write(command);
  }
  if(std::exchange(taken, false) && found_continuous) {
    std::ignore = scpi.write("INIT:CONT ON");
  }
  std::ignore = scpi.write("*CLS"); // none of these was checked
}

Result<bool> SiglentDevice::unit_changed() {
  auto const &table = tables.at(mode);
  auto const setting = std::ranges::find(table, std::string_view{"unit.power"}, &Setting::id);
  if(setting == table.end() || !available(*setting)) {
    return false;
  }
  return ask(setting->command + "?")
      .and_then([&](std::string const &reply) { return value_of(*setting, reply); })
      .transform([&](Value const &now) { return !same_value(held.at(setting->id), now); });
}

Result<std::optional<Frame>> SiglentDevice::swept_frame(Pending const &sweep) {
  Frame frame;
  frame.stream = measures_network() ? "s_parameters" : "spectrum";
  frame.settings_sequence = sweep.sequence;
  frame.time_start = sweep.wall_start;
  frame.time = std::chrono::system_clock::now();
  auto const parameters = schema().parameters;
  std::ranges::copy_if(values(), std::back_inserter(frame.provenance),
                       [&parameters](auto const &entry) { return find_parameter(parameters, entry.first)->shapes_data; });
  bool const zero_span = !measures_network() && held_number(held, "sweep.span", unknown) == 0; // x is time
  double start = 0;
  double stop = held_number(held, "sweep_time", unknown);
  auto const relabelled = unit_changed();
  if(!relabelled.has_value()) {
    return std::unexpected(relabelled.error());
  }
  bool changed = *relabelled;
  if(!zero_span) { // asked with each frame: the panel may have moved the window since the last look
    auto const edge = [this](std::string_view query) {
      return ask(query).transform([](std::string const &reply) { return parse_number(reply).value_or(unknown); });
    };
    auto const first = edge("FREQ:STAR?");
    auto const last = first.has_value() ? edge("FREQ:STOP?") : first;
    if(!last.has_value()) {
      return std::unexpected(last.error());
    }
    start = *first;
    stop = *last;
    changed = changed || !took(Value{held_number(held, "sweep.start", start)}, Value{start}) ||
              !took(Value{held_number(held, "sweep.stop", stop)}, Value{stop});
  }
  if(changed) {
    return std::optional<Frame>{};
  }
  for(auto const &[index, name] : enumerate(channels())) {
    auto channel = read_channel(name, static_cast<std::size_t>(index) + 1);
    if(!channel.has_value()) {
      return std::unexpected(channel.error());
    }
    frame.channels.push_back(*std::move(channel));
  }
  RFBENCH_ASSERT(!frame.channels.empty());
  auto const points_of = [](Channel const &channel) { return std::visit([](auto const &data) { return data.size(); }, channel.data); };
  std::size_t const points = points_of(frame.channels.front());
  if(points < 2 || std::ranges::any_of(frame.channels, [&](Channel const &channel) { return points_of(channel) != points; })) {
    return fail(Code::device_error, std::format("the traces do not have the same {} points", points));
  }
  if(!std::isfinite(start) || !std::isfinite(stop)) {
    return fail(Code::device_error, "the axis of the sweep is not known");
  }
  frame.x = Axis{.points = Grid{.start = start, .stop = stop, .count = static_cast<std::uint32_t>(points)}, .unit = zero_span ? "s" : "Hz"};
  return std::optional{std::move(frame)};
}

Result<Channel> SiglentDevice::read_channel(std::string const &channel, std::size_t number) {
  if(!measures_network()) {
    char const digit = channel[channel.size() - 2]; // of trace[n]
    return ask(std::format("TRAC:DATA? {}", digit)).and_then(parse_siglent_trace).transform([&](std::vector<float> levels) {
      return Channel{.id = channel, .unit = unit(), .data = std::move(levels)};
    });
  }
  auto const parts = send(std::format("CALC:PAR{}:SEL", number)).and_then([this] { return ask("CALC:DATA:FDAT?"); }).and_then(parse_siglent_trace);
  if(!parts.has_value()) {
    return std::unexpected(parts.error());
  }
  if(parts->size() % 2 != 0) {
    return fail(Code::device_error, std::format("{} has {} numbers, no whole pairs", channel, parts->size()));
  }
  std::vector<std::complex<float>> data;
  for(std::size_t index = 0; index < parts->size(); index += 2) {
    data.emplace_back((*parts)[index], (*parts)[index + 1]);
  }
  return Channel{.id = channel, .unit = "", .data = std::move(data)};
}

} // namespace rfbench::plugins::siglent
