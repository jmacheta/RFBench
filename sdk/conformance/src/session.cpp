// The probe and the session of the checks: the Progress and Sink that stops a device at the point a check asks for, and
// the device calls with their exceptions turned into failures.

#include "rfbench/conformance/session.hpp"

#include <algorithm>
#include <exception>
#include <utility>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"

namespace rfbench::conformance {

namespace {

// Runs one device call; an exception it lets out is a failure of the check and a device_error for the caller.
template <class T, class Call> device::Result<T> guarded(char const *what, Call call) {
  try {
    return call();
  } catch (std::exception const &error) {
    ADD_FAILURE() << what << " threw: " << error.what();
  } catch (...) {
    ADD_FAILURE() << what << " threw an exception that is not a std::exception";
  }
  return std::unexpected(device::Error{.code = device::Code::device_error, .message = std::string{what} + " threw", .id = ""});
}

// The error of a call on a device that did not open.
device::Error not_open(char const *what) {
  return device::Error{.code = device::Code::disconnected, .message = std::string{what} + ": the device is not open", .id = ""};
}

} // namespace

void Probe::report(double /*fraction*/, std::string_view /*note*/) {
  ++reports;
  if (armed_.has_value() && armed_->on_report) {
    fire(armed_->reason);
  }
}

void Probe::busy_until(SteadyTime /*expected_end*/, std::string_view /*note*/) {}

void Probe::not_busy() {}

device::StopReason Probe::stop_requested() const {
  if (fired_ != device::StopReason::none) {
    return fired_;
  }
  bool const first_seen = first_is_report_ ? reports > 0 : !frames.empty();
  if (first_limit_.count() > 0 && !first_seen && std::chrono::steady_clock::now() - started_ > first_limit_) {
    timed_out_ = true;
    return device::StopReason::close;
  }
  return device::StopReason::none;
}

void Probe::frame(device::Frame frame) {
  frames.push_back(std::move(frame));
  if (armed_.has_value() && !armed_->on_report && frames.size() >= armed_->frame_count) {
    fire(armed_->reason);
  }
}

void Probe::changed(device::Values values, std::uint64_t settings_sequence) {
  changes.emplace_back(std::move(values), settings_sequence);
}

void Probe::schema_changed() {}

void Probe::begin(std::chrono::milliseconds first_limit, bool first_is_report, std::optional<Arm> arm) {
  frames.clear();
  reports = 0;
  changes.clear();
  fired_ = device::StopReason::none;
  armed_ = arm;
  first_is_report_ = first_is_report;
  first_limit_ = first_limit;
  started_ = std::chrono::steady_clock::now();
  timed_out_ = false;
  requested_at_.reset();
}

void Probe::fire(device::StopReason reason) {
  fired_ = reason;
  armed_.reset();
  requested_at_ = std::chrono::steady_clock::now();
}

Session::Session(Fixture const &fixture, Check check) : fixture_{&fixture} {
  if (!fixture.open) {
    ADD_FAILURE() << "the fixture " << fixture.label << " has no open";
    return;
  }
  probe.begin(std::chrono::milliseconds{0}, false);
  auto opened = guarded<std::unique_ptr<device::Device>>("open", [&] { return fixture.open(check, host_, probe); });
  if (!opened.has_value()) {
    ADD_FAILURE() << "open failed: " << opened.error().message;
    return;
  }
  device_ = std::move(*opened);
}

std::vector<std::string> Session::sent() const {
  return fixture_->sent ? fixture_->sent() : std::vector<std::string>{};
}

device::Schema Session::schema() {
  if (device_ == nullptr) {
    return {};
  }
  auto result = guarded<device::Schema>("schema", [&] { return device::Result<device::Schema>{device_->schema()}; });
  return result.has_value() ? *result : device::Schema{};
}

device::Result<device::Values> Session::read(std::vector<device::Id> const &ids) {
  if (device_ == nullptr) {
    return std::unexpected(not_open("read"));
  }
  probe.begin(std::chrono::milliseconds{0}, false);
  return guarded<device::Values>("read", [&] { return device_->read(ids, probe); });
}

device::Result<device::WriteReport> Session::write(device::Values const &changes) {
  if (device_ == nullptr) {
    return std::unexpected(not_open("write"));
  }
  probe.begin(std::chrono::milliseconds{0}, false);
  auto report = guarded<device::WriteReport>("write", [&] { return device_->write(changes, probe); });
  if (report.has_value()) {
    latest_sequence = report->settings_sequence;
  }
  return report;
}

device::Result<device::Values> Session::run(device::Id const &action, device::Values const &arguments,
                                            std::chrono::milliseconds first_limit, std::optional<Probe::Arm> arm) {
  if (device_ == nullptr) {
    return std::unexpected(not_open("run"));
  }
  probe.begin(first_limit, true, arm);
  return guarded<device::Values>("run", [&] { return device_->run(action, arguments, probe); });
}

device::Result<void> Session::acquire(std::chrono::milliseconds first_limit, std::optional<Probe::Arm> arm) {
  if (device_ == nullptr) {
    return std::unexpected(not_open("acquire"));
  }
  probe.begin(first_limit, false, arm);
  auto result = guarded<void>("acquire", [&] { return device_->acquire(probe); });
  for (auto const &change : probe.changes) {
    latest_sequence = std::max(latest_sequence, change.second);
  }
  return result;
}

} // namespace rfbench::conformance
