#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"
#include "rfbench/conformance/session.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/test_support/latency.hpp"

namespace rfbench::conformance {

namespace {

using device::Frame;
using device::Schema;
using device::StopReason;

using Clock = std::chrono::steady_clock;

/** False when the write or the action fails. */
bool start_running(Session &session) {
  Fixture const &fixture = session.fixture();
  if(!fixture.running.has_value()) {
    return true;
  }
  if(!fixture.running->values.empty()) {
    auto report = session.write(fixture.running->values);
    if(!report.has_value()) {
      ADD_FAILURE() << "the running values do not write: " << report.error().message;
      return false;
    }
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, device::Outcome::rejected) << result.id << " is rejected: " << result.message;
    }
  }
  if(fixture.running->action.has_value()) {
    auto ran = session.run(*fixture.running->action, {});
    if(!ran.has_value()) {
      ADD_FAILURE() << "the running action " << *fixture.running->action << " failed: " << ran.error().message;
      return false;
    }
  }
  return true;
}

struct Stopped {
  Clock::duration after;           // the stop request, to the return
  Clock::duration longest_unasked; // without a stop_requested() call
};

/**
 * As the runner does: a call that returns without a stop is called again until the first-frame limit is spent. Nothing when
 * the stop did not fire.
 */
std::optional<Stopped> acquire_until_stop(Session &session, StopReason reason) {
  Fixture const &fixture = session.fixture();
  auto const started = Clock::now();
  Clock::duration unasked{0};
  while(true) {
    auto result = session.acquire(fixture.first_frame_limit, reason);
    // A close ends the call with cancelled; any other error is a failure.
    bool const closed_by_stop = !result.has_value() && result.error().code == device::Code::cancelled && session.probe.requested_at().has_value();
    if(!result.has_value() && !closed_by_stop) {
      ADD_FAILURE() << "acquire failed: " << result.error().message;
      return std::nullopt;
    }
    unasked = std::max(unasked, session.probe.longest_unasked());
    if(session.probe.requested_at().has_value()) {
      return Stopped{.after = Clock::now() - *session.probe.requested_at(), .longest_unasked = unasked};
    }
    if(session.probe.timed_out() || Clock::now() - started > fixture.first_frame_limit) {
      ADD_FAILURE() << "no frame within the first-frame limit of " << fixture.first_frame_limit.count() << " ms";
      return std::nullopt;
    }
  }
}

// For the parameters tagged iq.center and iq.sample_rate.
void check_iq_provenance(Frame const &frame, Schema const &schema) {
  for(auto const *tag : {"iq.center", "iq.sample_rate"}) {
    auto const *const parameter = device::find_tagged(schema.parameters, tag);
    EXPECT_TRUE(parameter != nullptr && device::find_value(frame.provenance, parameter->id) != nullptr)
        << frame.stream << ": an iq frame's provenance has no value of " << tag;
  }
}

// A frame carries the value of each readable shapes_data parameter.
void check_provenance(Frame const &frame, Schema const &schema) {
  for(auto const &parameter : schema.parameters) {
    if(parameter.shapes_data && parameter.access != device::Access::write) {
      EXPECT_NE(device::find_value(frame.provenance, parameter.id), nullptr)
          << frame.stream << ": the frame's provenance has no value of " << parameter.id << ", which shapes its data";
    }
  }
}

// Only a two-dimensional stream's frames have one.
void check_y_axis(Frame const &frame, device::Stream const &stream) {
  EXPECT_EQ(frame.y.has_value() ? frame.y->unit : std::string{}, stream.y_unit) << frame.stream << ": the frame's y axis is not the stream's";
}

void check_x_unit(Frame const &frame, Fixture const &fixture) {
  auto const unit = std::ranges::find(fixture.x_units, frame.stream, &StreamUnit::stream);
  if(unit == fixture.x_units.end()) {
    ADD_FAILURE() << "the fixture states no x unit for stream " << frame.stream;
  } else {
    EXPECT_EQ(frame.x.unit, unit->unit) << frame.stream << " has the wrong x unit";
  }
}

/** Check 6 has a cancel part of its own. */
bool cancel_opted_out(Fixture const &fixture) {
  return std::ranges::any_of(fixture.opt_outs, [](OptOut const &opt_out) { return opt_out.check == Check::stop && opt_out.part == "cancel"; });
}

/** False when no stop fired. */
bool stop_within(Session &session, StopReason reason, char const *name) {
  Fixture const &fixture = session.fixture();
  auto const elapsed = acquire_until_stop(session, reason);
  if(!elapsed.has_value()) {
    return false;
  }
  auto const limit = test_support::latency(fixture.stop_limit);
  auto const in_ms = [](Clock::duration time) { return std::chrono::duration_cast<std::chrono::milliseconds>(time).count(); };
  EXPECT_LE(elapsed->after, limit) << name << " ended acquire after " << in_ms(elapsed->after) << " ms";
  // the stop above comes from a frame's callback, where it is easy to see
  EXPECT_LE(elapsed->longest_unasked, limit) << "acquire did not ask for a stop for " << in_ms(elapsed->longest_unasked) << " ms";
  return true;
}

/** After its first progress report. */
void check_cancel(Session &session, Schema const &schema) {
  Fixture const &fixture = session.fixture();
  if(!fixture.cancel_action.has_value()) {
    if(!cancel_opted_out(fixture)) {
      ADD_FAILURE() << "the fixture names no cancel_action; a plugin without one opts out of the cancel part";
    }
    return;
  }
  auto const &cancel = *fixture.cancel_action;
  auto const action = std::ranges::find(schema.actions, cancel.id, &device::Action::id);
  if(action == schema.actions.end()) {
    ADD_FAILURE() << "the cancel_action " << cancel.id << " is not in the schema";
    return;
  }
  EXPECT_TRUE(action->long_running) << cancel.id << " is not long_running";
  EXPECT_TRUE(action->cancellable) << cancel.id << " is not cancellable";
  auto result = session.run(cancel.id, cancel.arguments, fixture.first_frame_limit, StopReason::cancel);
  if(session.probe.timed_out() || session.probe.reports == 0) {
    ADD_FAILURE() << cancel.id << " reports no progress within the first-frame limit";
    return;
  }
  if(result.has_value()) {
    ADD_FAILURE() << cancel.id << " ended without cancellation";
    return;
  }
  EXPECT_EQ(result.error().code, device::Code::cancelled) << cancel.id << " ended with " << result.error().message;
  if(session.probe.requested_at().has_value()) {
    EXPECT_LE(Clock::now() - *session.probe.requested_at(), test_support::latency(fixture.stop_limit))
        << cancel.id << " took longer than the stop limit to cancel";
  }
}

/** Nothing when the fixture has no safe write of a shapes_data parameter. */
SafeWrite const *shaping_write(Fixture const &fixture, Schema const &schema) {
  auto const found = std::ranges::find_if(fixture.safe_writes, [&](SafeWrite const &safe) {
    auto const *const parameter = device::find_parameter(schema.parameters, safe.id);
    return parameter != nullptr && parameter->shapes_data;
  });
  return found == fixture.safe_writes.end() ? nullptr : &*found;
}

/** The frames reach the settings sequence of a write, and then hold what the device reads. */
void check_frames_follow_a_write(Fixture const &fixture, SafeWrite const &safe) {
  // the device that takes any command; a replay fixture has none and opts out of the random writes
  Session session{fixture, Check::random_writes};
  // every value is read after an open, as the runner does
  if(!session.opened() || !session.read({}).has_value() || !start_running(session)) {
    ADD_FAILURE() << "the device that takes the write of " << safe.id << " does not start";
    return;
  }
  auto const report = session.write({{safe.id, safe.value}});
  if(!report.has_value()) {
    ADD_FAILURE() << safe.id << ": the write failed: " << report.error().message;
    return;
  }
  auto const started = Clock::now();
  std::optional<Frame> frame; // a copy: the next call clears the probe's
  while(!frame.has_value()) {
    if(!acquire_until_stop(session, StopReason::idle).has_value()) {
      return;
    }
    auto const found = std::ranges::find(session.probe.frames, session.latest_sequence, &Frame::settings_sequence);
    if(found != session.probe.frames.end()) {
      frame = *found;
    } else if(Clock::now() - started > fixture.first_frame_limit) {
      ADD_FAILURE() << "no frame of the settings sequence of the write of " << safe.id;
      return;
    }
  }
  Schema const schema = session.schema();
  auto const all = session.read({});
  if(!all.has_value()) {
    ADD_FAILURE() << "read of every value failed: " << all.error().message;
    return;
  }
  for(auto const &parameter : schema.parameters) {
    if(!parameter.shapes_data || parameter.access != device::Access::read_write) {
      continue;
    }
    auto const *const carried = device::find_value(frame->provenance, parameter.id);
    auto const *const held = device::find_value(*all, parameter.id);
    if(carried != nullptr && held != nullptr) {
      EXPECT_TRUE(value_equal(*held, *carried)) << frame->stream << ": the frame's provenance has another value of " << parameter.id
                                                << " than the device reads";
    }
  }
}

} // namespace

void check_frame_layout(Frame const &frame, Schema const &schema, std::uint64_t latest_sequence) {
  auto const stream = std::ranges::find(schema.streams, frame.stream, &device::Stream::id);
  if(stream == schema.streams.end()) {
    ADD_FAILURE() << "a frame of stream " << frame.stream << ", which the schema does not have";
    return;
  }
  std::vector<device::Id> channel_ids;
  channel_ids.reserve(frame.channels.size());
  for(auto const &channel : frame.channels) {
    channel_ids.push_back(channel.id);
  }
  EXPECT_EQ(channel_ids, stream->channels) << frame.stream << ": the channels are not the stream's, in its order";
  std::size_t const per_channel = device::frame_points(frame);
  for(auto const &channel : frame.channels) {
    std::size_t const size = std::visit([](auto const &data) { return data.size(); }, channel.data);
    EXPECT_EQ(size, per_channel) << frame.stream << " " << channel.id << " holds " << size << " values";
  }
  check_y_axis(frame, *stream);
  check_provenance(frame, schema);
  if(stream->kind == device::StreamKind::iq) {
    check_iq_provenance(frame, schema);
  }
  EXPECT_LE(frame.settings_sequence, latest_sequence) << frame.stream << ": the frame is newer than the device's settings";
}

void check_acquire(Fixture const &fixture) {
  Session session{fixture, Check::acquire};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  if(!start_running(session)) {
    return;
  }
  if(!acquire_until_stop(session, StopReason::idle).has_value()) {
    return;
  }
  if(session.probe.frames.empty()) {
    ADD_FAILURE() << "acquire delivered no frame";
    return;
  }
  for(auto const &frame : session.probe.frames) {
    check_frame_layout(frame, schema, session.latest_sequence);
    check_x_unit(frame, fixture);
  }
  session.close(); // a device may allow one instance per process
  bool const replayed = std::ranges::any_of(fixture.opt_outs, [](OptOut const &opt_out) { return opt_out.check == Check::random_writes; });
  if(auto const *const safe = shaping_write(fixture, schema); safe != nullptr && !replayed) {
    check_frames_follow_a_write(fixture, *safe);
  }
}

void check_stop(Fixture const &fixture) {
  Session session{fixture, Check::stop};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  if(!start_running(session)) {
    return;
  }
  if(!stop_within(session, StopReason::idle, "idle")) {
    return;
  }
  if(!stop_within(session, StopReason::pause, "pause")) {
    return;
  }
  // after a pause the next acquire delivers its frame, not a reply left over from the paused one
  if(!acquire_until_stop(session, StopReason::idle).has_value()) {
    return;
  }
  EXPECT_FALSE(session.probe.frames.empty()) << "the acquire after a pause delivers no frame";
  check_cancel(session, schema);
  stop_within(session, StopReason::close, "close");
}

} // namespace rfbench::conformance
