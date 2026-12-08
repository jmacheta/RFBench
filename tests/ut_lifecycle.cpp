// The instrument lifecycle of plan §2.6: the transition table of instrument_lifecycle.hpp walked pair by pair against a gated
// fake driver, and the §2.6 scenarios (open, close, disconnect, reopen, races) through the Engine, on the fake and on the sim.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "control_test_support.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/engine.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/instrument_lifecycle.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;
using control_test::eventually;
using control_test::inline_address;
using control_test::promised;
using rfbench::LifecycleCall;
using rfbench::LifecycleRule;
using rfbench::LifecycleState;
using rfbench::driver::fail;
using rfbench::driver::Result;
using ResultPointer = std::shared_ptr<rfbench::Result const>;

constexpr std::uint32_t fake_points = 11;

// How a life: instrument behaves, chosen by the address. Each is one lever a test pulls to park the instrument in a state, to
// make a driver call hang so a race becomes deterministic, or to make a call of the device fail.
enum class Mode : std::uint8_t { plain, slow_settings, slow_configure, gone, slow_open, slow_close, refuse_outputs, hang };

// One blocking lever: while armed, a matching driver call parks here until the test disarms it or the call is aborted.
class Gate {
public:
  void arm() {
    std::scoped_lock const lock{mutex};
    armed = true;
    inside = 0;
  }
  void disarm() {
    std::scoped_lock const lock{mutex};
    armed = false;
    cv.notify_all();
  }
  // Waits while armed, waking on disarm or when `aborted` turns true; returns whether abort woke it.
  template <class Aborted> bool wait(Aborted &&aborted) {
    std::unique_lock lock{mutex};
    if(!armed) {
      return false;
    }
    ++inside;
    cv.notify_all();
    while(armed && !aborted()) {
      cv.wait_for(lock, 1ms);
    }
    --inside; // the parked call has left: is_inside tells whether one is parked now, not whether one ever was
    return aborted();
  }
  [[nodiscard]] bool is_inside() {
    std::scoped_lock const lock{mutex};
    return inside > 0;
  }
  // Waits while armed and ignores abort: the driver call never returns until the test disarms it, so the engine's watchdog calls it hung.
  void wait_blocking() {
    std::unique_lock lock{mutex};
    if(!armed) {
      return;
    }
    ++inside;
    cv.notify_all();
    while(armed) {
      cv.wait_for(lock, 1ms);
    }
    --inside;
  }

private:
  std::mutex mutex;
  std::condition_variable cv;
  bool armed = false;
  int inside = 0;
};

// Everything the tests see of the fake. Tests pull one lever at a time and disarm_all() between them, so shared state is fine.
struct Fake {
  Gate settings;              // blocks a settings read (configure with no fields)
  Gate configure;             // blocks a real configure (configure with fields)
  Gate open_gate;             // blocks the driver open
  Gate close_gate;            // blocks the driver close
  Gate hang;                  // blocks an acquire forever, ignoring abort: the watchdog moves the instrument to Hung
  std::atomic<int> calls = 0; // capability calls the driver saw, so a test can check a refused call never reaches it
  std::mutex log_mutex;
  std::vector<std::string> log; // driver-side events in order, for the close/shutdown order checks
  std::atomic<int> next_id = 0;
};

Fake fake;

void log_event(std::string event) {
  std::scoped_lock const lock{fake.log_mutex};
  fake.log.push_back(std::move(event));
}

/**
 * Reads the mode out of a life: address.
 *
 * @param address the address
 *
 * @return the mode
 */
[[nodiscard]] Mode mode_of(std::string_view address) {
  if(address == "life:slow_settings") {
    return Mode::slow_settings;
  }
  if(address == "life:slow_configure") {
    return Mode::slow_configure;
  }
  if(address == "life:gone") {
    return Mode::gone;
  }
  if(address == "life:slow_open") {
    return Mode::slow_open;
  }
  if(address == "life:slow_close") {
    return Mode::slow_close;
  }
  if(address == "life:refuse_outputs") {
    return Mode::refuse_outputs;
  }
  if(address == "life:hang") {
    return Mode::hang;
  }
  return Mode::plain;
}

/**
 * Clears every lever, for teardown, so no fake call is left parked.
 */
void disarm_all() {
  fake.settings.disarm();
  fake.configure.disarm();
  fake.open_gate.disarm();
  fake.close_gate.disarm();
  fake.hang.disarm();
}

constexpr std::array<char const *, 2> life_capabilities{RFBENCH_SPECTRUM_V1, nullptr};

// A spectrum instrument the tests park in any state. A settings read (fields 0) can hang on the settings lever, a real configure
// on the configure lever, the open and the close each hang on their own lever, and gone says DISCONNECTED after its first call.
class LifeInstrument {
public:
  explicit LifeInstrument(Mode mode) : mode{mode}, id{++fake.next_id} { log_event("open#" + std::to_string(id)); }

  ~LifeInstrument() {
    if(mode == Mode::slow_close) {
      fake.close_gate.wait([] { return false; }); // parks the closing thread here: the instrument stays Closing until disarmed
    }
    log_event("close#" + std::to_string(id));
  }

  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = life_capabilities.data();
    return {};
  }

  static std::uint32_t capability_count() noexcept { return 1; }

  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the life driver has one capability");
    }
    info.index = 0;
    info.id = RFBENCH_SPECTRUM_V1;
    info.name = "analyzer";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }

  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    return index == 0 ? RfbenchCapability{.self = this, .ops = &rfbench::driver::spectrum_v1<LifeInstrument>} : RfbenchCapability{};
  }

  void abort() noexcept { gate.abort(); }

  Result outputs_off() {
    log_event("outputs_off#" + std::to_string(id));
    if(mode == Mode::refuse_outputs) {
      return fail(RFBENCH_ERROR_INTERNAL, "the outputs stick on");
    }
    return {};
  }

  Result limits(RfbenchSpectrumLimits &) {
    ++fake.calls;
    if(gone()) {
      return fail(RFBENCH_ERROR_DISCONNECTED, "gone");
    }
    return {};
  }

  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
    ++fake.calls;
    rfbench::driver::AbortGate::Call const call{gate};
    if(gone()) {
      return fail(RFBENCH_ERROR_DISCONNECTED, "gone");
    }
    note_first_read();
    bool const is_settings_read = requested.fields == 0;
    if(is_settings_read && mode == Mode::slow_settings && fake.settings.wait([&] { return gate.aborted(); })) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    if(!is_settings_read && mode == Mode::slow_configure && fake.configure.wait([&] { return gate.aborted(); })) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    report(applied);
    return {};
  }

  Result acquire(std::int64_t, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
    ++fake.calls;
    rfbench::driver::AbortGate::Call const call{gate};
    if(gone()) {
      return fail(RFBENCH_ERROR_DISCONNECTED, "gone");
    }
    if(mode == Mode::hang) {
      fake.hang.wait_blocking(); // the call never returns until the test disarms it: the engine's watchdog moves it to Hung
    }
    report(applied);
    std::this_thread::sleep_for(1ms);
    trace.points = fake_points;
    if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < fake_points) {
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has eleven points");
    }
    auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
    for(std::uint32_t point = 0; point < fake_points; ++point) {
      levels[point] = static_cast<float>(point);
    }
    trace.levels.channels = 1;
    return {};
  }

private:
  Mode mode;
  int id;
  rfbench::driver::AbortGate gate;
  std::atomic<bool> seen_one = false;
  std::atomic<bool> read_logged = false; // the first driver call of this instrument, logged so reopen's outputs-off can be ordered

  void note_first_read() {
    if(!read_logged.exchange(true)) {
      log_event("read#" + std::to_string(id));
    }
  }

  // In gone and refuse_outputs modes the first call succeeds and every later one says the device is gone; in other modes it is never gone.
  [[nodiscard]] bool gone() {
    if(mode != Mode::gone && mode != Mode::refuse_outputs) {
      return false;
    }
    return seen_one.exchange(true);
  }

  void report(RfbenchSpectrumSettings &applied) const {
    applied.fields = RFBENCH_SPECTRUM_FREQUENCY;
    applied.center_hz = 1e9;
    applied.span_hz = 2e6;
    applied.settings_generation = 1;
  }
};

RfbenchStatus life_discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *) noexcept {
  RfbenchDeviceInfo device{.struct_size = sizeof(device),
                           .reserved0 = 0,
                           .address = "life:plain",
                           .vendor = "RFBench",
                           .model = "Life fake",
                           .serial = "",
                           .label = "life"};
  found(context, &device);
  return RFBENCH_OK;
}

RfbenchStatus life_open(RfbenchHost const *, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    Mode const mode = mode_of(address);
    if(mode == Mode::slow_open) {
      log_event("open_start");
    }
    fake.open_gate.wait([] { return false; }); // parks any opening thread while the lever is armed, including a reopen's
    instrument->self = std::make_unique<LifeInstrument>(mode).release();
    instrument->ops = &rfbench::driver::instrument_ops<LifeInstrument>;
    return {};
  });
}

constexpr RfbenchDriver life_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "life", .discover = life_discover, .open = life_open};
constexpr std::array<RfbenchDriver const *, 1> life_drivers{&life_driver};
constexpr RfbenchPlugin life_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                    .name = "life",
                                    .version = "1",
                                    .drivers = life_drivers.data(),
                                    .driver_count = 1,
                                    .reserved0 = 0,
                                    .shutdown = nullptr};

[[maybe_unused]] bool const life_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &life_plugin; });

// Records whether a call was refused synchronously, and with what status.
struct Acceptance {
  std::atomic<bool> answered = false;
  std::atomic<int> status = -1; // a refused status, or -1 when the call completed with a value
};

/**
 * Tells whether a synchronous answer carried a refusal.
 *
 * @param flag the acceptance record of a call that already returned
 *
 * @return the refusal status, or nullopt when the call was accepted
 */
[[nodiscard]] std::optional<RfbenchStatus> refused(Acceptance const &flag) {
  int const status = flag.status.load();
  return flag.answered.load() && status >= 0 ? std::optional{static_cast<RfbenchStatus>(status)} : std::nullopt;
}

/**
 * Makes a Done callback that notes its outcome in a shared record the caller keeps alive.
 *
 * @tparam T the done value type
 *
 * @return the callback and the record to read after the call returns
 */
template <class T> [[nodiscard]] std::pair<rfbench::Done<T>, std::shared_ptr<Acceptance>> observe_done() {
  auto flag = std::make_shared<Acceptance>();
  rfbench::Done<T> done = [flag](std::expected<T, rfbench::Error> result) {
    if(!result.has_value()) {
      flag->status.store(static_cast<int>(result.error().status));
    }
    flag->answered.store(true);
  };
  return {std::move(done), flag};
}

/**
 * The address a parked instrument sits at, so an open or reopen in the table test targets the same held address.
 *
 * @param state the state the test reaches
 *
 * @return the address
 */
[[nodiscard]] std::string_view address_for(LifecycleState state) {
  switch(state) {
  case LifecycleState::opening:
    return "life:slow_settings";
  case LifecycleState::busy:
    return "life:slow_configure";
  case LifecycleState::disconnected:
    return "life:gone";
  case LifecycleState::hung:
    return "life:hang";
  case LifecycleState::closing:
    return "life:slow_close";
  case LifecycleState::closed:
  case LifecycleState::open:
  case LifecycleState::streaming:
    return "life:plain";
  }
  return "life:plain";
}

/**
 * Opens an instrument through the engine and waits until it reaches Open.
 *
 * @param engine the engine
 * @param address the address
 *
 * @return the control
 */
std::shared_ptr<rfbench::InstrumentControl> open_to_open(rfbench::Engine &engine, std::string_view address) {
  auto opened = engine.open(address);
  EXPECT_TRUE(opened.has_value()) << opened.error().message;
  auto control = std::move(opened).value();
  EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));
  return control;
}

/**
 * Puts an instrument at `address` into `state`, leaving the lever that holds it there armed.
 *
 * @param engine the engine
 * @param state the state to reach
 * @param keep holds a subscriber alive so a parked Streaming instrument keeps sweeping for the whole case
 *
 * @return the control, null for Closing (which needs another thread)
 */
[[nodiscard]] std::shared_ptr<rfbench::InstrumentControl> park(rfbench::Engine &engine, LifecycleState state,
                                                               std::shared_ptr<rfbench::Subscriber> &keep) {
  auto const address = address_for(state);
  switch(state) {
  case LifecycleState::closed: {
    auto control = open_to_open(engine, address);
    engine.close(address); // the address is freed and the handle we keep reads Closed; calls on it are refused
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::closed; }));
    return control;
  }
  case LifecycleState::closing:
    return nullptr; // reached inside check_rule, where a background close parks in the driver close
  case LifecycleState::opening:
    fake.settings.arm();
    return engine.open(address).value(); // the first settings read parks: the instrument sits in Opening
  case LifecycleState::open:
    return open_to_open(engine, address);
  case LifecycleState::busy: {
    auto control = open_to_open(engine, address);
    fake.configure.arm();
    auto request = rfbench::make_spectrum_settings();
    request.center_hz = 2e9;
    request.span_hz = 2e6;
    request.fields = RFBENCH_SPECTRUM_FREQUENCY;
    control->spectrum()->configure(1, request, [](auto const &) {}); // a real configure that blocks: the instrument is Busy
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::busy; }));
    return control;
  }
  case LifecycleState::streaming: {
    auto control = open_to_open(engine, address);
    keep = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest); // held for the whole case: it keeps the instrument sweeping
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::streaming; }));
    return control;
  }
  case LifecycleState::disconnected: {
    auto control = open_to_open(engine, address); // the initial settings read is the gone driver's one allowed call
    auto [gone_done, gone] = promised<rfbench::SpectrumLimits>();
    control->spectrum()->limits(0, std::move(gone_done)); // the next call says gone: the instrument becomes Disconnected
    EXPECT_FALSE(gone.get().has_value());
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::disconnected; }));
    return control;
  }
  case LifecycleState::hung: {
    auto control = open_to_open(engine, address); // the settings read of a hang instrument is not the blocking call; only the acquire is
    fake.hang.arm();
    keep = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest); // the sweep's acquire parks forever: the watchdog calls it hung
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::hung; })) << "the watchdog did not move the instrument to Hung";
    return control;
  }
  }
  return nullptr;
}

/**
 * Issues one call kind and returns why it was refused, or nullopt when it was accepted. A lifecycle refusal answers synchronously on
 * this thread, so a call that has not answered by the time it returns was accepted (it queued or is running) — never a hang.
 *
 * @param engine the engine
 * @param control the instrument handle, replaced when an open or reopen hands out a new one
 * @param address the instrument's address
 * @param call the call kind
 *
 * @return the refusal status, or nullopt when the call was accepted
 */
[[nodiscard]] std::optional<RfbenchStatus> issue(rfbench::Engine &engine, std::shared_ptr<rfbench::InstrumentControl> &control,
                                                 std::string_view address, LifecycleCall call) {
  switch(call) {
  case LifecycleCall::open: {
    auto opened = engine.open(address);
    if(opened.has_value()) {
      control = std::move(opened).value();
      return std::nullopt;
    }
    return opened.error().status;
  }
  case LifecycleCall::reopen: {
    auto opened = engine.reopen(address);
    if(opened.has_value()) {
      control = std::move(opened).value();
      return std::nullopt;
    }
    return opened.error().status;
  }
  case LifecycleCall::read: {
    auto [done, flag] = observe_done<rfbench::SpectrumLimits>();
    control->spectrum()->limits(0, std::move(done));
    return refused(*flag);
  }
  case LifecycleCall::configure: {
    auto [done, flag] = observe_done<RfbenchSpectrumSettings>();
    control->spectrum()->configure(0, rfbench::make_spectrum_settings(), std::move(done));
    return refused(*flag);
  }
  case LifecycleCall::acquire: {
    auto [done, flag] = observe_done<ResultPointer>();
    control->spectrum()->acquire(0, 5s, std::move(done));
    return refused(*flag);
  }
  case LifecycleCall::outputs_off: {
    auto [done, flag] = observe_done<void>();
    control->outputs_off(std::move(done));
    return refused(*flag);
  }
  case LifecycleCall::subscribe: // handled in check_rule: a refusal is a null pointer, it carries no status to compare
    return std::nullopt;
  case LifecycleCall::unsubscribe:
    control->spectrum()->remove_subscriber(nullptr); // cleanup, never refused
    return std::nullopt;
  case LifecycleCall::take: {
    auto taken = control->take(1, false);
    return taken.has_value() ? std::nullopt : std::optional{taken.error().status};
  }
  case LifecycleCall::release:
    control->release(1); // void; a refused release is a silent no-op
    return std::nullopt;
  case LifecycleCall::abort:
    control->abort(); // void, allowed everywhere
    return std::nullopt;
  case LifecycleCall::close:
    control->close(); // void, allowed everywhere; call_once makes a second close wait
    return std::nullopt;
  }
  return std::nullopt;
}

/**
 * Tells whether the engine shows the state a permitted call left the address in, tolerating that a settled Opening reads as Open and a
 * completed Close reads as Closed.
 *
 * @param engine the engine
 * @param address the address
 * @param want the state the table names
 *
 * @return whether the address settled into a state that matches want
 */
[[nodiscard]] bool settled_to(rfbench::Engine &engine, std::string_view address, LifecycleState want) {
  return eventually([&] {
    auto const now = engine.state(address);
    if(now == want) {
      return true;
    }
    if(want == LifecycleState::opening) {
      return now == LifecycleState::open; // a fast first read already finished
    }
    if(want == LifecycleState::closing) {
      return now == LifecycleState::closed; // close runs through Closing into Closed and returns there
    }
    return false;
  });
}

/**
 * The fake's driver-side log, in order.
 *
 * @return the events
 */
[[nodiscard]] std::vector<std::string> fake_log() {
  std::scoped_lock const lock{fake.log_mutex};
  return fake.log;
}

/**
 * The position of the first log event that contains a text.
 *
 * @param event the text to look for
 *
 * @return its position, or -1 when it never appears
 */
[[nodiscard]] int log_position(std::string_view event) {
  auto const log = fake_log();
  for(std::size_t index = 0; index < log.size(); ++index) {
    if(log[index].find(event) != std::string::npos) {
      return static_cast<int>(index);
    }
  }
  return -1;
}

/**
 * One capability class of the sim and the controller-level calls that exercise it, for the §2.6 scenario table. The scenario faults use
 * until_reopen, so the second open of the address — the Engine's reopen — meets the device after it came back.
 */
struct ClassScenario {
  std::string_view name;
  std::string body;                                                        // the scenario JSON, with its disconnect fault
  std::function<RfbenchStatus(rfbench::InstrumentControl &)> class_call;   // one acquire or configure of the instance's controller
  std::function<RfbenchStatus(rfbench::InstrumentControl &)> refused_read; // a read of the same controller, for the refusal checks
  std::function<std::shared_ptr<rfbench::Subscriber>(rfbench::InstrumentControl &)> subscribe; // nullptr for a class that does not stream
};

inline std::string last_error_message; // the message behind the last run_status failure, for the failure text

/**
 * Issues one control call through issue, waits for its answer, and reports the status.
 *
 * @tparam T the done value type
 * @tparam Issue a callable handed the Done callback
 *
 * @param issue issues the control call
 *
 * @return RFBENCH_OK when the call delivered a value, else the status it failed with
 */
template <class T, class Issue> [[nodiscard]] RfbenchStatus run_status(Issue &&issue) {
  auto [done, result] = promised<T>();
  issue(std::move(done));
  auto outcome = result.get();
  if(outcome.has_value()) {
    return RFBENCH_OK;
  }
  last_error_message = outcome.error().message;
  return outcome.error().status;
}

/**
 * The transition-table test for one (state, call) pair: reach the state, issue the call, check the table's outcome and the entered state.
 *
 * @param rule the pair
 */
void check_rule(LifecycleRule const &rule) {
  disarm_all();
  rfbench::Engine engine;
  std::shared_ptr<rfbench::InstrumentControl> control;
  std::shared_ptr<rfbench::Subscriber> keep; // a streaming case's subscriber, held for the whole case
  std::jthread closer;                       // runs close() for the Closing state, parked in the driver close
  // Runs the teardown even when an ASSERT returns from check_rule early: a parked lever would otherwise hang the joins.
  const struct Cleaner {
    std::shared_ptr<rfbench::Subscriber> &keep;
    std::jthread &closer;
    ~Cleaner() {
      keep.reset();
      disarm_all();
      if(closer.joinable()) {
        closer.join();
      }
    }
  } cleaner{keep, closer};
  if(rule.from == LifecycleState::closing) {
    fake.close_gate.arm();
    control = open_to_open(engine, "life:slow_close");
    closer = std::jthread([&engine] { engine.close("life:slow_close"); }); // the close blocks in the driver close, leaving Closing
    EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::closing; })) << "the close began on the instrument";
  } else {
    control = park(engine, rule.from, keep);
  }

  auto const address = address_for(rule.from);

  if(rule.from == LifecycleState::closing && rule.call == LifecycleCall::close) {
    // The table allows a close in the Closing state: a second close waits for the running one and then completes.
    std::atomic<bool> returned = false;
    std::jthread second([&control, &returned] {
      control->close();
      returned = true;
    });
    disarm_all(); // let the running close finish, so the waiting one can return
    second.join();
    closer.join();
    EXPECT_TRUE(returned) << "a second close is allowed and completes";
    return;
  }

  if(rule.call == LifecycleCall::subscribe) { // the only call whose refusal is observable as a null pointer, not a status
    auto subscriber = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest);
    EXPECT_EQ(subscriber != nullptr, rule.outcome == RFBENCH_OK) << to_string(rule.from) << "+" << to_string(rule.call);
    if(subscriber != nullptr) {
      control->spectrum()->remove_subscriber(subscriber);
    }
    return; // Cleaner tears the case down
  }

  auto const status = issue(engine, control, address, rule.call);

  if(rule.outcome != RFBENCH_OK) {
    ASSERT_TRUE(status.has_value()) << to_string(rule.from) << "+" << to_string(rule.call) << " was accepted; the table refuses it";
    EXPECT_EQ(*status, rule.outcome) << to_string(rule.from) << "+" << to_string(rule.call);
  } else if(rule.to.has_value()) {
    EXPECT_TRUE(settled_to(engine, address, *rule.to)) << to_string(rule.from) << "+" << to_string(rule.call) << " entered "
                                                       << to_string(engine.state(address)) << ", the table says " << to_string(*rule.to);
  } else {
    EXPECT_FALSE(status.has_value()) << to_string(rule.from) << "+" << to_string(rule.call)
                                     << " the table allows this call, so it must not be refused out right";
  }
}

} // namespace

// The table covers every (state, call) pair exactly once, and its outcomes stay within the vocabulary of plan §2.6 — plus
// RFBENCH_ERROR_IN_USE, which the engine's held-address rule adds to the open row (§2.6 speaks of "same address twice").
TEST(InstrumentLifecycle, TableCoversEveryStateAndCall) {
  std::set<std::pair<int, int>> pairs;
  for(auto const &rule : rfbench::lifecycle_table()) {
    auto const inserted = pairs.emplace(static_cast<int>(rule.from), static_cast<int>(rule.call)).second;
    EXPECT_TRUE(inserted) << "the table lists " << to_string(rule.from) << "+" << to_string(rule.call) << " twice";
    EXPECT_TRUE(rule.outcome == RFBENCH_OK || rule.outcome == RFBENCH_ERROR_WRONG_STATE || rule.outcome == RFBENCH_ERROR_DISCONNECTED ||
                rule.outcome == RFBENCH_ERROR_BUSY || rule.outcome == RFBENCH_ERROR_IN_USE)
        << "an outcome outside the plan §2.6 vocabulary at " << to_string(rule.from) << "+" << to_string(rule.call);
  }
  EXPECT_EQ(pairs.size(), 8U * 12U) << "every state meets every call once";
}

// A parameterized test over the transition table: one case per (state, call) pair.
class TransitionTable : public ::testing::TestWithParam<LifecycleRule> {
public:
  /**
   * Names a case after its state and call.
   *
   * @param info the parameter
   *
   * @return the test name
   */
  [[nodiscard]] static std::string name(::testing::TestParamInfo<LifecycleRule> const &info) {
    return std::string{to_string(info.param.from)} + "_" + std::string{to_string(info.param.call)};
  }
};

TEST_P(TransitionTable, AnswersAsTheTableSays) { check_rule(GetParam()); }

INSTANTIATE_TEST_SUITE_P(Pairs, TransitionTable,
                         ::testing::ValuesIn(std::vector<LifecycleRule>(rfbench::lifecycle_table().begin(), rfbench::lifecycle_table().end())),
                         TransitionTable::name);

// The behavior the moved disconnected-instrument tests carried: the state listener learns Disconnected, and the refused calls
// answer at once without reaching the driver.
TEST(InstrumentLifecycle, DisconnectNotifiesTheListenerAndRefusedCallsNeverReachTheDriver) {
  disarm_all();
  std::atomic<bool> told = false;
  auto instrument = rfbench::Instrument::open("life:gone");
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  int const id = fake.next_id.load(); // the gone instrument, the only one this test made
  auto control = std::make_shared<rfbench::InstrumentControl>(std::move(instrument).value(),
                                                              [&](LifecycleState state) { told = told || state == LifecycleState::disconnected; });
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::open; })); // the initial settings read is gone's one allowed call

  auto [first_done, first] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(0, std::move(first_done));
  EXPECT_FALSE(first.get().has_value());
  EXPECT_EQ(control->state(), LifecycleState::disconnected);
  EXPECT_TRUE(told) << "the listener saw Disconnected";

  int const calls_before = fake.calls.load();
  EXPECT_EQ(run_status<rfbench::SpectrumLimits>([&control](auto done) { control->spectrum()->limits(0, std::move(done)); }),
            RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(run_status<RfbenchSpectrumSettings>(
                [&control](auto done) { control->spectrum()->configure(0, rfbench::make_spectrum_settings(), std::move(done)); }),
            RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(run_status<ResultPointer>([&control](auto done) { control->spectrum()->acquire(0, 2s, std::move(done)); }), RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(run_status<void>([&control](auto done) { control->outputs_off(std::move(done)); }), RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest), nullptr);
  auto const taken = control->take(1, false);
  ASSERT_FALSE(taken.has_value());
  EXPECT_EQ(taken.error().status, RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(fake.calls.load(), calls_before) << "the refused calls never reached the driver";

  control->close();
  EXPECT_EQ(control->state(), LifecycleState::closed);
  EXPECT_NE(log_position("close#" + std::to_string(id)), -1) << "the close released the dead handle";
  EXPECT_EQ(log_position("outputs_off#" + std::to_string(id)), -1) << "a closed instrument whose device is gone gets no outputs_off";
}

namespace {

using EngineOpen = std::expected<std::shared_ptr<rfbench::InstrumentControl>, rfbench::Error>;

} // namespace

// ---- the Engine: the one place that opens and closes instruments ----

TEST(EngineLifecycle, RefusesADeviceThatDoesNotExistAndFreesTheAddress) {
  disarm_all();
  rfbench::Engine engine;
  auto const first = engine.open("missing:device");
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  auto const again = engine.open("missing:device"); // a failed open frees the address: the attempt can repeat
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "the address is free again, not stuck in Opening";
}

TEST(EngineLifecycle, RepeatedAndParallelOpensOfOneAddressHaveOneWinner) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:plain");
  auto const held = engine.open("life:plain"); // another opener of a held address
  ASSERT_FALSE(held.has_value());
  EXPECT_EQ(held.error().status, RFBENCH_ERROR_IN_USE);
  engine.close("life:plain");
  auto const repeated = engine.open("life:plain"); // closed: the address opens again
  ASSERT_TRUE(repeated.has_value()) << repeated.error().message;

  fake.open_gate.arm();
  std::optional<EngineOpen> racing;
  std::jthread opener([&] { racing = engine.open("life:slow_open"); }); // an open that parks in the driver
  ASSERT_TRUE(eventually([&] { return fake.open_gate.is_inside(); }));
  auto const parallel = engine.open("life:slow_open"); // a parallel open of the same address meets it Opening
  ASSERT_FALSE(parallel.has_value());
  EXPECT_EQ(parallel.error().status, RFBENCH_ERROR_IN_USE);
  fake.open_gate.disarm();
  opener.join();
  ASSERT_TRUE(racing->has_value()) << "the parked open completes with the instrument";
  engine.close("life:slow_open");
  engine.close("life:plain");
}

TEST(EngineLifecycle, OpeningDuringDiscoverSucceeds) {
  disarm_all();
  rfbench::Engine engine;
  std::jthread scanner([] { std::ignore = rfbench::discover(); }); // plugin.h: discover never disturbs an open
  auto opened = engine.open("life:plain");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  scanner.join();
  EXPECT_TRUE(eventually([&] { return opened->get()->state() == LifecycleState::open; }));
}

TEST(EngineLifecycle, CloseDuringOpenClosesTheInstrumentWhenTheOpenCompletes) {
  disarm_all();
  rfbench::Engine engine;
  fake.open_gate.arm();
  std::optional<EngineOpen> result;
  std::jthread opener([&] { result = engine.open("life:slow_open"); });
  ASSERT_TRUE(eventually([&] { return fake.open_gate.is_inside(); }));
  std::jthread closer([&engine] { engine.close("life:slow_open"); }); // close meets the open in progress: it waits for the open
  fake.open_gate.disarm();                                            // let the open finish: the instrument goes closed before it is ever handed out
  closer.join();
  opener.join();
  ASSERT_TRUE(result.has_value());
  // Whichever order the two threads take, the instrument ends closed and the address is freed: either the close caught the open and it is
  // never handed out, or the open finished first and the close closed the instrument the opener got back.
  if(result->has_value()) {
    EXPECT_EQ(result->value()->state(), LifecycleState::closed);
  } else {
    EXPECT_EQ(result->error().status, RFBENCH_ERROR_ABORTED);
  }
  EXPECT_EQ(engine.state("life:slow_open"), LifecycleState::closed);
  ASSERT_TRUE(engine.open("life:slow_open").has_value()) << "the address is free to open again after a close during open";
}

TEST(EngineLifecycle, DoubleCloseDoesNothing) {
  disarm_all();
  rfbench::Engine engine;
  open_to_open(engine, "life:plain");
  engine.close("life:plain");
  engine.close("life:plain"); // idempotent
  engine.close("life:never-opened");
  EXPECT_EQ(engine.state("life:plain"), LifecycleState::closed);
}

TEST(EngineLifecycle, ShutdownClosesInReverseOrderWithOutputsOffFirst) {
  disarm_all();
  {
    std::scoped_lock const lock{fake.log_mutex};
    fake.log.clear();
  }
  rfbench::Engine engine;
  open_to_open(engine, "life:aa-first"); // the second-opened address sorts FIRST: only the real order of opening can put its close first
  int const first_id = fake.next_id.load();
  open_to_open(engine, "life:zz-second");
  int const second_id = fake.next_id.load();
  engine.shutdown();
  auto const log = fake_log();
  auto const at = [&](std::string_view event) {
    for(std::size_t index = 0; index < log.size(); ++index) {
      if(log[index] == event) {
        return static_cast<int>(index);
      }
    }
    return -1;
  };
  std::vector<std::string> const wanted{"open#" + std::to_string(first_id),         "open#" + std::to_string(second_id),
                                        "outputs_off#" + std::to_string(second_id), "close#" + std::to_string(second_id),
                                        "outputs_off#" + std::to_string(first_id),  "close#" + std::to_string(first_id)};
  int previous = -1;
  for(std::string const &event : wanted) {
    int const position = at(event);
    ASSERT_NE(position, -1) << event << " never happened";
    EXPECT_GT(position, previous) << event << " is out of order in the driver log";
    previous = position;
  }
  EXPECT_EQ(engine.state("life:aa-first"), LifecycleState::closed);
  EXPECT_EQ(engine.state("life:zz-second"), LifecycleState::closed);
}

TEST(EngineLifecycle, ShutdownRefusesLaterOpensAndReopens) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:plain");
  engine.shutdown();
  EXPECT_EQ(engine.state("life:plain"), LifecycleState::closed);
  auto const again = engine.open("life:plain");
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().status, RFBENCH_ERROR_WRONG_STATE) << "an engine that shut down opens nothing more";
  auto const re = engine.reopen("life:plain");
  ASSERT_FALSE(re.has_value());
  EXPECT_EQ(re.error().status, RFBENCH_ERROR_WRONG_STATE) << "and reopens nothing more";
  EXPECT_EQ(control->state(), LifecycleState::closed);
}

TEST(EngineLifecycle, ReopenSwitchesTheOutputsOffBeforeAnyOtherCall) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:gone"); // the initial settings read is the gone driver's one allowed call
  auto [done, gone] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(0, std::move(done));
  EXPECT_FALSE(gone.get().has_value());
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::disconnected; }));

  auto reopened = engine.reopen("life:gone");
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  control = std::move(reopened).value();
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));
  int const fresh = fake.next_id.load(); // the reopened instrument is the one the fake made last
  int const off = log_position("outputs_off#" + std::to_string(fresh));
  int const read = log_position("read#" + std::to_string(fresh));
  ASSERT_NE(off, -1) << "the reopen switched the outputs off";
  ASSERT_NE(read, -1) << "the reopened instrument read its settings";
  EXPECT_LT(off, read) << "the outputs went off before anything else reached the returned device";
  engine.close("life:gone");
}

TEST(EngineLifecycle, ReopenRefusedWhenTheFreshDeviceCannotSwitchItsOutputsOff) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:refuse_outputs"); // the initial settings read is this device's one allowed call
  auto [done, gone] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(0, std::move(done));
  EXPECT_FALSE(gone.get().has_value());
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::disconnected; }));

  auto const reopened = engine.reopen("life:refuse_outputs");
  ASSERT_FALSE(reopened.has_value()) << "a device that keeps its outputs on is not handed out";
  EXPECT_EQ(reopened.error().status, RFBENCH_ERROR_INTERNAL);
  EXPECT_EQ(engine.state("life:refuse_outputs"), LifecycleState::closed) << "the refused reopen frees the address it had reserved";
  auto const again = engine.open("life:refuse_outputs");
  ASSERT_TRUE(again.has_value()) << again.error().message << "the address is openable again after the refused reopen";
  engine.close("life:refuse_outputs");
}

TEST(EngineLifecycle, AControlClosedWithoutTheEngineKeepsTheAddressHeld) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:plain");
  control->close(); // closed directly, not through the Engine: the engine still holds the address
  auto const again = engine.open("life:plain");
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().status, RFBENCH_ERROR_IN_USE) << "a Closed control inside a held entry is not a free address";
  engine.close("life:plain"); // the Engine frees the address it holds
  EXPECT_TRUE(engine.open("life:plain").has_value()) << "the address opens again once the Engine released it";
}

TEST(EngineLifecycle, CloseDuringReopenClosesTheInstrumentTheReopenBrought) {
  disarm_all();
  rfbench::Engine engine;
  auto control = open_to_open(engine, "life:gone");
  auto [first_done, first] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(0, std::move(first_done));
  ASSERT_FALSE(first.get().has_value());
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::disconnected; }));

  fake.open_gate.arm(); // the reopen's new open parks: the address stays reserved while a close arrives
  std::optional<EngineOpen> result;
  std::jthread reopener([&] { result = engine.reopen("life:gone"); });
  ASSERT_TRUE(eventually([&] { return fake.open_gate.is_inside(); }));
  std::jthread closer([&engine] { engine.close("life:gone"); }); // close meets the reserved reopen
  fake.open_gate.disarm();
  closer.join();
  reopener.join();
  ASSERT_TRUE(result.has_value());
  // Whichever order the two take, the address ends closed and never left open: either the close overtook the reopen, or the reopen
  // finished and the close closed the instrument it handed back.
  if(result->has_value()) {
    EXPECT_EQ(result->value()->state(), LifecycleState::closed);
  } else {
    EXPECT_EQ(result->error().status, RFBENCH_ERROR_ABORTED);
  }
  EXPECT_EQ(engine.state("life:gone"), LifecycleState::closed) << "the address ends closed, never left open by a reopen a close overtook";
}

// ---- §2.6 scenarios per capability class, through the Engine, on the sim ----

namespace {

std::array<ClassScenario, 6> const class_scenarios{{
    {"spectrum", R"({"capabilities":[{"class":"spectrum.v1"}],"faults":{"disconnect_blocks":2,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<ResultPointer>([&control](auto done) { control.spectrum()->acquire(0, 5s, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<rfbench::SpectrumLimits>([&control](auto done) { control.spectrum()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) { return control.spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest); }},
    {"iq", R"({"capabilities":[{"class":"iq.v1"}],"faults":{"disconnect_blocks":2,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<ResultPointer>([&control](auto done) { control.iq()->acquire(0, 5s, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchIqLimits>([&control](auto done) { control.iq()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) { return control.iq()->add_subscriber(rfbench::Subscriber::Policy::latest); }},
    {"signal_source", R"({"capabilities":[{"class":"signal_source.v1"}],"faults":{"disconnect_calls":1,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchSignalSourceSettings>(
           [&control](auto done) { control.signal_source()->configure(0, rfbench::make_source_settings(), std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchSignalSourceLimits>([&control](auto done) { control.signal_source()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &) { return std::shared_ptr<rfbench::Subscriber>{}; }},
    {"waveform", R"({"capabilities":[{"class":"waveform.v1"}],"faults":{"disconnect_blocks":2,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<ResultPointer>([&control](auto done) { control.waveform()->acquire(0, 5s, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchWaveformLimits>([&control](auto done) { control.waveform()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) { return control.waveform()->add_subscriber(rfbench::Subscriber::Policy::latest); }},
    {"power_sensor", R"({"capabilities":[{"class":"power_sensor.v1"}],"faults":{"disconnect_blocks":2,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<ResultPointer>([&control](auto done) { control.power_sensor()->acquire(0, 5s, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchPowerSensorLimits>([&control](auto done) { control.power_sensor()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) { return control.power_sensor()->add_subscriber(rfbench::Subscriber::Policy::latest); }},
    {"s_parameters", R"({"capabilities":[{"class":"s_parameters.v1"}],"faults":{"disconnect_blocks":2,"until_reopen":true}})",
     [](rfbench::InstrumentControl &control) {
       return run_status<ResultPointer>([&control](auto done) { control.s_parameters()->acquire(0, 5s, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) {
       return run_status<RfbenchSParametersLimits>([&control](auto done) { control.s_parameters()->limits(0, std::move(done)); });
     },
     [](rfbench::InstrumentControl &control) { return control.s_parameters()->add_subscriber(rfbench::Subscriber::Policy::latest); }},
}};

} // namespace

class ClassScenarios : public ::testing::TestWithParam<ClassScenario> {
public:
  /**
   * Names a case after its capability class.
   *
   * @param info the parameter
   *
   * @return the test name
   */
  [[nodiscard]] static std::string name(::testing::TestParamInfo<ClassScenario> const &info) { return std::string{info.param.name}; }
};

// The §2.6 disconnect cycle for one capability class: the class call works, the device goes away, every call answers DISCONNECTED
// at once, and the Engine's reopen brings a working device back.
TEST_P(ClassScenarios, DisconnectAndReopenThroughTheEngine) {
  ClassScenario const &test = GetParam();
  disarm_all();
  rfbench::Engine engine;
  auto const address = inline_address(test.body);
  auto opened = engine.open(address);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  auto control = std::move(opened).value();
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));

  // The class streams through its controller and its subscriber: the queue gets a result just like the acquire does. A null
  // subscription is a class that carries no stream (the source).
  auto const subscription = test.subscribe(*control);
  // The class call works while the device is present; a mid-sweep fault may already strike within the first acquire.
  RfbenchStatus status = test.class_call(*control);
  EXPECT_TRUE(status == RFBENCH_OK || status == RFBENCH_ERROR_DISCONNECTED) << test.name << ": " << last_error_message;
  if(subscription != nullptr && status == RFBENCH_OK) {
    EXPECT_TRUE(subscription->next(5s).result != nullptr) << test.name << ": the subscriber got no result";
  }
  for(int tries = 0; status == RFBENCH_OK && tries < 20; ++tries) {
    status = test.class_call(*control); // the scenario fault strikes within a bounded number of calls
  }
  ASSERT_EQ(status, RFBENCH_ERROR_DISCONNECTED) << test.name;
  EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::disconnected; }));

  EXPECT_EQ(test.refused_read(*control), RFBENCH_ERROR_DISCONNECTED) << test.name << ": a read of the gone device answers at once";
  EXPECT_EQ(run_status<void>([&control](auto done) { control->outputs_off(std::move(done)); }), RFBENCH_ERROR_DISCONNECTED);
  auto const taken = control->take(1, false);
  ASSERT_FALSE(taken.has_value());
  EXPECT_EQ(taken.error().status, RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(test.subscribe(*control), nullptr) << test.name << ": a gone device refuses a new subscription";
  ASSERT_FALSE(engine.open(address).has_value());
  EXPECT_EQ(engine.open(address).error().status, RFBENCH_ERROR_IN_USE) << "the dead handle still holds the address";

  auto reopened = engine.reopen(address);
  ASSERT_TRUE(reopened.has_value()) << test.name << ": " << reopened.error().message;
  control = std::move(reopened).value();
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));
  EXPECT_EQ(test.class_call(*control), RFBENCH_OK) << test.name << ": the class works again after the device came back";

  engine.close(address);
  EXPECT_EQ(engine.state(address), LifecycleState::closed);
  engine.close(address); // a second close is a no-op
}

INSTANTIATE_TEST_SUITE_P(Classes, ClassScenarios, ::testing::ValuesIn(class_scenarios), ClassScenarios::name);
