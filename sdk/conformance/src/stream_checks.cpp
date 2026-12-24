// Checks 5 and 6: the frames of a running device, and the stops of its calls within their limits.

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

namespace rfbench::conformance {

namespace {

using device::Axis;
using device::Frame;
using device::Grid;
using device::Schema;
using device::StopReason;

using Clock = std::chrono::steady_clock;

/**
 * The number of points an axis holds, for a grid or a list of points.
 *
 * @param axis the axis
 *
 * @return the number of points
 */
std::size_t axis_count(Axis const &axis) {
  if(std::holds_alternative<Grid>(axis.points)) {
    return std::get<Grid>(axis.points).count;
  }
  return std::get<std::vector<double>>(axis.points).size();
}

/**
 * Writes the running values of the fixture and runs its action.
 *
 * @param session the session of the check
 * @param fixture the offline device with its running state
 *
 * @return false when the write or the action fails, true otherwise
 */
bool start_running(Session &session, Fixture const &fixture) {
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

/**
 * Calls acquire with the arm until the stop fires, as the runner does: a call that returns without a stop is called again
 * until the first-frame limit is spent.
 *
 * @param session the session of the check
 * @param fixture the offline device, with its first-frame limit
 * @param arm the stop the calls fire
 *
 * @return the time from the stop request to the return, nothing when the stop did not fire
 */
std::optional<Clock::duration> acquire_until_stop(Session &session, Fixture const &fixture, Probe::Arm arm) {
  auto const started = Clock::now();
  while(true) {
    auto result = session.acquire(fixture.first_frame_limit, arm);
    // A close ends the call with cancelled; any other error is a failure
    bool const closed_by_stop = !result.has_value() && result.error().code == device::Code::cancelled && session.probe.requested_at().has_value();
    if(!result.has_value() && !closed_by_stop) {
      ADD_FAILURE() << "acquire failed: " << result.error().message;
      return std::nullopt;
    }
    if(session.probe.requested_at().has_value()) {
      return Clock::now() - *session.probe.requested_at();
    }
    if(session.probe.timed_out() || Clock::now() - started > fixture.first_frame_limit) {
      ADD_FAILURE() << "no frame within the first-frame limit of " << fixture.first_frame_limit.count() << " ms";
      return std::nullopt;
    }
  }
}

// An iq frame's provenance holds the values of the parameters tagged iq.center and iq.sample_rate.
void check_iq_provenance(Frame const &frame, Schema const &schema) {
  for(auto const *tag : {"iq.center", "iq.sample_rate"}) {
    auto const *const parameter = device::find_tagged(schema.parameters, tag);
    EXPECT_TRUE(parameter != nullptr && device::find_value(frame.provenance, parameter->id) != nullptr)
        << frame.stream << ": an iq frame's provenance has no value of " << tag;
  }
}

// Every frame says what it was measured with: the value of each readable shapes_data parameter.
void check_provenance(Frame const &frame, Schema const &schema) {
  for(auto const &parameter : schema.parameters) {
    if(parameter.shapes_data && parameter.access != device::Access::write) {
      EXPECT_NE(device::find_value(frame.provenance, parameter.id), nullptr)
          << frame.stream << ": the frame's provenance has no value of " << parameter.id << ", which shapes its data";
    }
  }
}

// A two-dimensional frame's y axis is in the unit its stream states, and only such a stream's frames have one.
void check_y_axis(Frame const &frame, device::Stream const &stream) {
  EXPECT_EQ(frame.y.has_value() ? frame.y->unit : std::string{}, stream.y_unit) << frame.stream << ": the frame's y axis is not the stream's";
}

/**
 * Checks one frame against the schema: its stream, channels, value counts, x unit and settings sequence.
 *
 * @param frame the frame delivered by acquire
 * @param schema the schema of the device
 * @param fixture the offline device, with the x units of its streams
 * @param latest_sequence the settings sequence the session has seen
 */
void check_frame(Frame const &frame, Schema const &schema, Fixture const &fixture, std::uint64_t latest_sequence) {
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
  std::size_t per_channel = axis_count(frame.x);
  if(frame.y.has_value()) {
    per_channel *= axis_count(*frame.y);
  }
  for(auto const &channel : frame.channels) {
    std::size_t const size = std::visit([](auto const &data) { return data.size(); }, channel.data);
    EXPECT_EQ(size, per_channel) << frame.stream << " " << channel.id << " holds " << size << " values";
  }
  check_y_axis(frame, *stream);
  check_provenance(frame, schema);
  if(stream->kind == device::StreamKind::iq) {
    check_iq_provenance(frame, schema);
  }
  auto const unit = std::ranges::find(fixture.x_units, frame.stream, &StreamUnit::stream);
  if(unit == fixture.x_units.end()) {
    ADD_FAILURE() << "the fixture states no x unit for stream " << frame.stream;
  } else {
    EXPECT_EQ(frame.x.unit, unit->unit) << frame.stream << " has the wrong x unit";
  }
  EXPECT_LE(frame.settings_sequence, latest_sequence) << frame.stream << ": the frame is newer than the device's settings";
}

/**
 * Whether the fixture opts out of the cancel part of check 6.
 *
 * @param fixture the offline device
 *
 * @return true when the fixture's opt_outs holds the cancel part of check 6
 */
bool cancel_opted_out(Fixture const &fixture) {
  return std::ranges::any_of(fixture.opt_outs, [](OptOut const &opt_out) { return opt_out.check == Check::stop && opt_out.part == "cancel"; });
}

/**
 * Stops acquire after its first frame with the reason: the call returns within the stop limit of the request.
 *
 * @param session the session of the check
 * @param fixture the offline device, with its stop limit
 * @param reason the stop reason to request
 * @param name the reason's name, for the failure message
 *
 * @return false when no stop fired, true otherwise
 */
bool stop_within(Session &session, Fixture const &fixture, StopReason reason, char const *name) {
  auto const elapsed = acquire_until_stop(session, fixture, Probe::Arm{.reason = reason, .frame_count = 1, .on_report = false});
  if(!elapsed.has_value()) {
    return false;
  }
  EXPECT_LE(*elapsed, fixture.stop_limit) << name << " ended acquire after "
                                          << std::chrono::duration_cast<std::chrono::milliseconds>(*elapsed).count() << " ms";
  return true;
}

/**
 * Cancels the cancellable action after its first progress report: it returns cancelled within the stop limit.
 *
 * @param session the session of the check
 * @param fixture the offline device, with its cancel_action and stop limit
 * @param schema the schema of the device, which names the action's flags
 */
void check_cancel(Session &session, Fixture const &fixture, Schema const &schema) {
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
  auto result = session.run(cancel.id, cancel.arguments, fixture.first_frame_limit,
                            Probe::Arm{.reason = StopReason::cancel, .frame_count = 1, .on_report = true});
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
    EXPECT_LE(Clock::now() - *session.probe.requested_at(), fixture.stop_limit) << cancel.id << " took longer than the stop limit to cancel";
  }
}

} // namespace

void check_acquire(Fixture const &fixture) {
  Session session{fixture, Check::acquire};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  if(!start_running(session, fixture)) {
    return;
  }
  if(!acquire_until_stop(session, fixture, Probe::Arm{.reason = StopReason::idle, .frame_count = 1, .on_report = false}).has_value()) {
    return;
  }
  if(session.probe.frames.empty()) {
    ADD_FAILURE() << "acquire delivered no frame";
    return;
  }
  for(auto const &frame : session.probe.frames) {
    check_frame(frame, schema, fixture, session.latest_sequence);
  }
}

void check_stop(Fixture const &fixture) {
  Session session{fixture, Check::stop};
  if(!session.opened()) {
    return;
  }
  Schema const schema = session.schema();
  if(!start_running(session, fixture)) {
    return;
  }
  if(!stop_within(session, fixture, StopReason::idle, "idle")) {
    return;
  }
  if(!stop_within(session, fixture, StopReason::pause, "pause")) {
    return;
  }
  // after a pause the next acquire delivers its frame, not a reply left over from the paused one
  if(!acquire_until_stop(session, fixture, Probe::Arm{.reason = StopReason::idle, .frame_count = 1, .on_report = false}).has_value()) {
    return;
  }
  EXPECT_FALSE(session.probe.frames.empty()) << "the acquire after a pause delivers no frame";
  check_cancel(session, fixture, schema);
  stop_within(session, fixture, StopReason::close, "close");
}

} // namespace rfbench::conformance
