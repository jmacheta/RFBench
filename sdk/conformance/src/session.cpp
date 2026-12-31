#include "rfbench/conformance/session.hpp"

#include <algorithm>
#include <exception>
#include <utility>

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"

namespace rfbench::conformance {

namespace {

/** An exception the call lets out is a failure of the check and a device_error for the caller. */
template <class T, class Call> device::Result<T> guarded(char const *what, Call call) {
  try {
    return call();
  } catch(std::exception const &error) {
    ADD_FAILURE() << what << " threw: " << error.what();
  } catch(...) {
    ADD_FAILURE() << what << " threw an exception that is not a std::exception";
  }
  return std::unexpected(device::Error{.code = device::Code::device_error, .message = std::string{what} + " threw", .id = ""});
}

device::Error not_open(char const *what) {
  return device::Error{.code = device::Code::disconnected, .message = std::string{what} + ": the device is not open", .id = ""};
}

} // namespace

void Probe::report(double /*fraction*/, std::string_view /*note*/) {
  ++reports;
  if(armed != device::StopReason::none && first == First::report) {
    fire(armed);
  }
}

void Probe::busy_until(SteadyTime /*expected_end*/, std::string_view /*note*/) {}

void Probe::not_busy() {}

void Probe::asked() const {
  auto const now = std::chrono::steady_clock::now();
  longest = std::max(longest, now - asked_at);
  asked_at = now;
}

device::StopReason Probe::stop_requested() const {
  asked();
  if(fired != device::StopReason::none) {
    return fired;
  }
  bool const first_seen = first == First::report ? reports > 0 : !frames.empty();
  if(first_wait.count() > 0 && !first_seen && std::chrono::steady_clock::now() - started_at > first_wait) {
    overdue = true;
    return device::StopReason::close;
  }
  return device::StopReason::none;
}

void Probe::frame(device::Frame frame) {
  frames.push_back(std::move(frame));
  if(armed != device::StopReason::none && first == First::frame) {
    fire(armed);
  }
}

void Probe::changed(device::Values values, std::uint64_t settings_sequence) { changes.emplace_back(std::move(values), settings_sequence); }

void Probe::schema_changed() { ++schema_changes; }

void Probe::begin(First expected_first, std::chrono::milliseconds first_limit, device::StopReason at_first) {
  frames.clear();
  reports = 0;
  schema_changes = 0;
  changes.clear();
  fired = device::StopReason::none;
  armed = at_first;
  first = expected_first;
  first_wait = first_limit;
  started_at = std::chrono::steady_clock::now();
  asked_at = started_at;
  longest = {};
  overdue = false;
  stop_at.reset();
}

void Probe::fire(device::StopReason reason) {
  fired = reason;
  armed = device::StopReason::none;
  stop_at = std::chrono::steady_clock::now();
}

Session::Session(Fixture const &fixture, Check check, std::string const &mode) : target{&fixture} {
  if(!fixture.open) {
    ADD_FAILURE() << "the fixture " << fixture.label << " has no open";
    return;
  }
  probe.begin(Probe::First::frame, std::chrono::milliseconds{0}, device::StopReason::none);
  latest_sequence = fixture.settings_sequence;
  auto opened = guarded<std::unique_ptr<device::Device>>(
      "open", [&] { return !mode.empty() && fixture.open_mode ? fixture.open_mode(mode, host, probe) : fixture.open(check, host, probe); });
  if(!opened.has_value()) {
    ADD_FAILURE() << "open failed: " << opened.error().message;
    return;
  }
  instance = std::move(*opened);
}

std::vector<std::string> Session::sent() const { return target->sent ? target->sent() : std::vector<std::string>{}; }

device::Schema Session::schema() {
  if(instance == nullptr) {
    return {};
  }
  auto result = guarded<device::Schema>("schema", [&] { return device::Result<device::Schema>{instance->schema()}; });
  return result.has_value() ? *result : device::Schema{};
}

device::Result<device::Values> Session::read(std::vector<device::Id> const &ids) {
  if(instance == nullptr) {
    return std::unexpected(not_open("read"));
  }
  probe.begin(Probe::First::frame, std::chrono::milliseconds{0}, device::StopReason::none);
  return guarded<device::Values>("read", [&] { return instance->read(ids, probe); });
}

device::Result<device::WriteReport> Session::write(device::Values const &changes) {
  if(instance == nullptr) {
    return std::unexpected(not_open("write"));
  }
  probe.begin(Probe::First::frame, std::chrono::milliseconds{0}, device::StopReason::none);
  auto report = guarded<device::WriteReport>("write", [&] { return instance->write(changes, probe); });
  if(report.has_value()) {
    latest_sequence = report->settings_sequence;
  }
  return report;
}

device::Result<device::Values> Session::run(device::Id const &action, device::Values const &arguments, std::chrono::milliseconds first_limit,
                                            device::StopReason at_first) {
  if(instance == nullptr) {
    return std::unexpected(not_open("run"));
  }
  probe.begin(Probe::First::report, first_limit, at_first);
  return guarded<device::Values>("run", [&] { return instance->run(action, arguments, probe); });
}

device::Result<void> Session::acquire(std::chrono::milliseconds first_limit, device::StopReason at_first) {
  if(instance == nullptr) {
    return std::unexpected(not_open("acquire"));
  }
  probe.begin(Probe::First::frame, first_limit, at_first);
  auto result = guarded<void>("acquire", [&] { return instance->acquire(probe); });
  probe.end();
  for(auto const &change : probe.changes) {
    latest_sequence = std::max(latest_sequence, change.second);
  }
  return result;
}

} // namespace rfbench::conformance
