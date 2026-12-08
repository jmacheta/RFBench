// The control thread of an instrument, against the sim and a probe driver of the test.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "control_test_support.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;
using control_test::eventually;
using control_test::open;
using control_test::promised;
using rfbench::LifecycleState;
using rfbench::driver::fail;
using rfbench::driver::Result;
using ResultPointer = std::shared_ptr<rfbench::Result const>;

constexpr std::array<char const *, 2> probe_capabilities{RFBENCH_SPECTRUM_V1, nullptr};
constexpr float stale_marker = -999.0F; // the first level of the trace that the stale probe returns with the old generation
constexpr std::uint32_t probe_points = 11;

// How the probe behaves, by address: probe:plain, probe:blocking, probe:slow_config, probe:stale, probe:silent, probe:wave,
// probe:failing, probe:parking, probe:slow_start, probe:overrun.
enum class Mode : std::uint8_t { plain, blocking, slow_config, stale, silent, wave, failing, parking, slow_start, overrun };
// wave alternates -10 and -20 dB, plain counts up; failing answers every acquire with DEVICE; parking holds the first acquire and
// the first configure until the test releases them; slow_start holds its sweep start, and its acquire too while no start ran, like
// a driver whose sweep start is slow; overrun holds its first acquire, then answers a stale trace and holds the settings read-back
// of that round, until the test releases each

// What the test sees of the probe driver; one probe instrument is open at a time.
struct Probe {
  std::mutex mutex;
  std::set<std::thread::id> threads; // the threads that called configure, limits or acquire
  std::atomic<int> aborts = 0;
  std::atomic<int> configures = 0;
  std::atomic<int> stale_traces = 0;
  std::atomic<void *> buffer = nullptr;            // the block the last acquire wrote its levels into
  std::atomic<int> device_failures = 0;            // acquires the failing probe answered with DEVICE
  std::atomic<std::int64_t> acquire_parked_at = 0; // the steady clock nanoseconds the parking probe's last acquire reached the driver
  std::atomic<int> configure_parks = 0;            // configures the parking probe has entered its hold with
  std::atomic<int> starts = 0;                     // sweep starts the slow_start probe has entered its hold with
  std::atomic<int> acquires = 0;                   // acquires the overrun probe has taken since open
  std::atomic<int> settings_parks = 0;             // settings reads the overrun probe has entered its hold with
  std::mutex park_mutex;                           // guards the release flags, with park_cv
  std::condition_variable park_cv;
  std::atomic<bool> release_acquire = false;   // set by the test: held acquires answer and later ones answer at once
  std::atomic<bool> release_configure = false; // set by the test: the held configure answers
  std::atomic<bool> release_start = false;     // set by the test: the held sweep start answers
  std::atomic<bool> release_settings = false;  // set by the test: the held settings read answers
};

Probe probe;

// A spectrum driver whose behavior the address picks. Blocking calls ignore the first abort and end with the second.
class ProbeInstrument {
public:
  explicit ProbeInstrument(Mode mode) : mode{mode}, stale{mode == Mode::overrun} {}

  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = probe_capabilities.data();
    return {};
  }

  static std::uint32_t capability_count() noexcept { return 1; }

  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the probe has one capability instance");
    }
    info.index = 0;
    info.id = RFBENCH_SPECTRUM_V1;
    info.name = "analyzer";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }

  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    return index == 0 ? RfbenchCapability{.self = this, .ops = &rfbench::driver::spectrum_v1<ProbeInstrument>} : RfbenchCapability{};
  }

  void abort() noexcept {
    if(++probe.aborts > 1) {
      gate.abort();
    }
  }

  static Result limits(RfbenchSpectrumLimits &) {
    note_thread();
    return {};
  }

  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
    rfbench::driver::AbortGate::Call const call{gate};
    note_thread();
    if(mode == Mode::parking && requested.fields != 0) { // only a real configure is held; the settings read of the open answers at once
      ++probe.configure_parks;
      hold(probe.release_configure);
      report(applied);
      return {};
    }
    if(requested.fields != 0) {
      ++probe.configures;
      if(mode == Mode::blocking || mode == Mode::slow_config) { // slow_config parks the configure yet streams traces, to test a job abort
        return block();
      }
      center_hz = requested.center_hz;
      ++generation;
      stale = mode == Mode::stale;
    }
    if(mode == Mode::overrun && requested.fields == 0 && probe.release_acquire && probe.settings_parks == 0) {
      ++probe.settings_parks; // the settings read-back of the overrun round's stale trace: hold it while its call still runs
      hold(probe.release_settings);
    }
    report(applied);
    return {};
  }

  Result start_spectrum() {
    rfbench::driver::AbortGate::Call const call{gate};
    if(mode == Mode::slow_start) { // the sweep start the engine should time with a call's own budget, not the round's floor
      ++probe.starts;
      hold(probe.release_start);
    }
    return {};
  }

  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
    rfbench::driver::AbortGate::Call const call{gate};
    note_thread();
    report(applied);
    switch(mode) {
    case Mode::failing:
      ++probe.device_failures;
      return fail(RFBENCH_ERROR_DEVICE, "the probe broke");
    case Mode::parking:
      probe.acquire_parked_at = std::chrono::steady_clock::now().time_since_epoch().count();
      hold(probe.release_acquire);
      return fail(RFBENCH_ERROR_DEVICE, "the parked acquire went away");
    case Mode::slow_start:
      if(probe.starts == 0) { // a driver that starts the sweep inside acquire, for the engine that asks no start of its own
        hold(probe.release_start);
      }
      break; // the trace of the started sweep follows
    case Mode::overrun:
      if(++probe.acquires == 1) { // this round will outlive the watchdog floor of its slice
        probe.acquire_parked_at = std::chrono::steady_clock::now().time_since_epoch().count();
        hold(probe.release_acquire);
      }
      break; // the trace follows; the first one carries the old generation, so the round reads the settings back
    case Mode::blocking:
      return block();
    case Mode::silent:
      std::this_thread::sleep_for(std::chrono::nanoseconds{timeout_ns});
      return fail(RFBENCH_ERROR_TIMEOUT, "nothing yet");
    default:
      break;
    }
    std::this_thread::sleep_for(1ms);
    trace.points = probe_points;
    if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < probe_points) {
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the probe trace has " + std::to_string(probe_points) + " points");
    }
    auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
    probe.buffer = trace.levels.data;
    for(std::uint32_t point = 0; point < probe_points; ++point) {
      levels[point] = mode == Mode::wave ? (sequence % 2 == 0 ? -10.0F : -20.0F) : static_cast<float>(sequence);
    }
    trace.levels.channels = 1; // the probe has no negative peaks
    ++sequence;
    trace.start_hz = center_hz - 1e6;
    trace.stop_hz = center_hz + 1e6;
    trace.settings_generation = generation;
    if(stale) {
      stale = false;
      levels[0] = stale_marker;
      trace.settings_generation = generation - 1;
      ++probe.stale_traces;
    }
    return {};
  }

private:
  Mode mode;
  rfbench::driver::AbortGate gate;
  std::uint64_t generation = 1;
  double center_hz = 1e9;
  bool stale = false; // the next trace carries the generation before the last configure
  std::uint64_t sequence = 0;

  static void note_thread() {
    std::scoped_lock const lock{probe.mutex};
    probe.threads.insert(std::this_thread::get_id());
  }

  [[nodiscard]] Result block() const {
    while(!gate.aborted()) {
      std::this_thread::sleep_for(1ms);
    }
    return fail(RFBENCH_ERROR_ABORTED, "aborted");
  }

  static void hold(std::atomic<bool> const &release_flag) {
    std::unique_lock lock{probe.park_mutex};
    probe.park_cv.wait(lock, [&] { return release_flag.load(); });
  }

  void report(RfbenchSpectrumSettings &applied) const {
    applied.fields = RFBENCH_SPECTRUM_FREQUENCY;
    applied.center_hz = center_hz;
    applied.span_hz = 2e6;
    applied.settings_generation = generation;
  }
};

/**
 * Releases a held probe call under the park mutex, so a caller past its predicate check cannot sleep on a flag it has not seen.
 *
 * @param release_flag the flag the held call waits on
 */
void release_probe_call(std::atomic<bool> &release_flag) {
  {
    std::scoped_lock const lock{probe.park_mutex};
    release_flag = true;
  }
  probe.park_cv.notify_all();
}

RfbenchStatus probe_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) noexcept { return RFBENCH_OK; }

RfbenchStatus probe_open(RfbenchHost const *, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    std::string_view const name{address};
    Mode const mode = name == "probe:blocking"      ? Mode::blocking
                      : name == "probe:slow_config" ? Mode::slow_config
                      : name == "probe:stale"       ? Mode::stale
                      : name == "probe:silent"      ? Mode::silent
                      : name == "probe:wave"        ? Mode::wave
                      : name == "probe:failing"     ? Mode::failing
                      : name == "probe:parking"     ? Mode::parking
                      : name == "probe:slow_start"  ? Mode::slow_start
                      : name == "probe:overrun"     ? Mode::overrun
                                                    : Mode::plain;
    {
      std::scoped_lock const lock{probe.mutex};
      probe.threads.clear();
    }
    probe.aborts = 0;
    probe.configures = 0;
    probe.stale_traces = 0;
    probe.buffer = nullptr;
    probe.device_failures = 0;
    probe.acquire_parked_at = 0;
    probe.configure_parks = 0;
    probe.starts = 0;
    probe.acquires = 0;
    probe.settings_parks = 0;
    probe.release_acquire = false;
    probe.release_configure = false;
    probe.release_start = false;
    probe.release_settings = false;
    instrument->self = std::make_unique<ProbeInstrument>(mode).release();
    instrument->ops = &rfbench::driver::instrument_ops<ProbeInstrument>;
    return {};
  });
}

constexpr RfbenchDriver probe_driver{
    .struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "probe", .discover = probe_discover, .open = probe_open};
constexpr std::array<RfbenchDriver const *, 1> probe_drivers{&probe_driver};
constexpr RfbenchPlugin probe_plugin{.struct_size = sizeof(RfbenchPlugin),
                                     .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                     .name = "probe",
                                     .version = "1",
                                     .drivers = probe_drivers.data(),
                                     .driver_count = 1,
                                     .reserved0 = 0,
                                     .shutdown = nullptr};

[[maybe_unused]] bool const probe_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &probe_plugin; });

/**
 * Makes a request for a center frequency.
 *
 * @param center_hz the center
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings centered(double center_hz) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = center_hz;
  settings.span_hz = 2e6;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY;
  return settings;
}

// The traces one Subscriber queue delivered, read on a thread of the test until the limit is reached or this object goes.
class Collected {
public:
  /**
   * Drains a queue in a thread of its own.
   *
   * @param subscriber the queue to read
   * @param limit the traces to keep
   */
  explicit Collected(std::shared_ptr<rfbench::Subscriber> subscriber, std::size_t limit = 50) : queue{std::move(subscriber)} {
    reader = std::jthread([this, limit](std::stop_token const &stop) {
      while(count < limit && !stop.stop_requested()) {
        auto const delivery = queue->next(10ms);
        if(delivery.result != nullptr) {
          std::scoped_lock const lock{mutex};
          traces.push_back(delivery.result);
          ++count;
        }
      }
    });
  }

  Collected(Collected const &) = delete;
  Collected &operator=(Collected const &) = delete;

  /** Stops the reader; the traces it got stay. */
  ~Collected() = default;

  /** Stops the reader early; the traces it got stay and the count stops growing. */
  void stop() {
    reader.request_stop();
    reader.join();
  }

  std::shared_ptr<rfbench::Subscriber> queue;
  std::mutex mutex;
  std::vector<ResultPointer> traces;
  std::atomic<std::size_t> count = 0;

private:
  std::jthread reader;
};

/**
 * Drops what the queue holds and then reads a number of fresh deliveries: only traces taken after this call can come back.
 *
 * @param queue the subscriber queue
 * @param wanted how many traces to read
 *
 * @return the traces, short of wanted only on a timeout
 */
[[nodiscard]] std::vector<ResultPointer> take_fresh(std::shared_ptr<rfbench::Subscriber> const &queue, std::size_t wanted) {
  while(queue->next(0ns).result != nullptr) { // everything published before now
  }
  std::vector<ResultPointer> out;
  while(out.size() < wanted) {
    auto const delivery = queue->next(5s);
    if(delivery.result == nullptr) {
      break;
    }
    out.push_back(delivery.result);
  }
  return out;
}

/**
 * Adds a queue subscriber, sets a trace mode and returns the traces delivered after the configure answered.
 *
 * @param control the instrument
 * @param mode the trace mode
 * @param count the average count
 * @param wanted how many traces to collect
 *
 * @return the traces
 */
[[nodiscard]] std::vector<ResultPointer> traces_in_mode(rfbench::InstrumentControl &control, RfbenchTraceMode mode, std::uint32_t count,
                                                        std::size_t wanted) {
  auto const queue = control.spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 1000);
  auto request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_TRACE_MODE;
  request.trace_mode = mode;
  request.average_count = count;
  auto [done, applied] = promised<RfbenchSpectrumSettings>();
  control.spectrum()->configure(0, request, std::move(done));
  EXPECT_TRUE(applied.get().has_value());
  auto const traces = take_fresh(queue, wanted); // the engine drops traces of the old generation, so these are all of the new mode
  control.spectrum()->remove_subscriber(queue);
  return traces;
}

} // namespace

TEST(InstrumentControl, RunsRequestsInOrderOnOneThread) {
  auto control = open("probe:plain");
  std::vector<int> order; // control thread only until the last future is ready
  std::vector<std::future<std::expected<RfbenchSpectrumSettings, rfbench::Error>>> results;
  for(int index = 0; index < 20; ++index) {
    auto [done, future] = promised<RfbenchSpectrumSettings>();
    control->spectrum()->configure(0, centered(1e9 + index), [&order, index, done = std::move(done)](auto result) mutable {
      order.push_back(index);
      done(std::move(result));
    });
    results.push_back(std::move(future));
    control->spectrum()->limits(0, [](auto const &) {});
  }
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 1000);
  Collected collected(queue);
  for(int index = 0; index < 20; ++index) {
    auto const applied = results[static_cast<std::size_t>(index)].get();
    ASSERT_TRUE(applied.has_value());
    EXPECT_EQ(applied->center_hz, 1e9 + index);
  }
  ASSERT_TRUE(eventually([&] { return collected.count >= 3; }));
  control->spectrum()->remove_subscriber(queue);
  EXPECT_TRUE(std::ranges::is_sorted(order));
  EXPECT_EQ(order.size(), 20U);
  std::scoped_lock const lock{probe.mutex};
  ASSERT_EQ(probe.threads.size(), 1U);
  EXPECT_NE(*probe.threads.begin(), std::this_thread::get_id());
}

TEST(InstrumentControl, AbortEndsABlockingCallByRepeatingItAndKeepsTheQueue) {
  auto control = open("probe:blocking");
  auto [configure_done, configured] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(1, centered(2e9), std::move(configure_done));
  auto [limits_done, limited] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(2, std::move(limits_done));
  ASSERT_TRUE(eventually([&] { return probe.configures == 1; }));
  EXPECT_EQ(control->state(), LifecycleState::busy);
  auto const start = std::chrono::steady_clock::now();
  control->abort();
  auto const result = configured.get();
  EXPECT_LT(std::chrono::steady_clock::now() - start, 1s);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, RFBENCH_ERROR_ABORTED);
  EXPECT_GE(probe.aborts, 2) << "the probe ignores the first abort";
  EXPECT_TRUE(limited.get().has_value()) << "the request queued behind the aborted one runs";
}

TEST(InstrumentControl, AClientAbortsOnlyItsOwnRequests) {
  auto control = open("probe:blocking");
  auto [first_done, first] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(1, centered(2e9), std::move(first_done));
  auto [own_done, own] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(1, std::move(own_done));
  auto [other_done, other] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(2, std::move(other_done));
  auto [waiting_done, waiting] = promised<ResultPointer>();
  control->spectrum()->acquire(1, 10s, std::move(waiting_done));
  ASSERT_TRUE(eventually([&] { return probe.configures == 1; }));
  control->abort(3);
  EXPECT_EQ(first.wait_for(50ms), std::future_status::timeout) << "another client's abort leaves the running call";
  control->abort(1);
  for(auto status : {first.get().error().status, own.get().error().status, waiting.get().error().status}) {
    EXPECT_EQ(status, RFBENCH_ERROR_ABORTED);
  }
  auto const other_result = other.get();
  EXPECT_TRUE(other_result.has_value()) << other_result.error().message;
}

TEST(InstrumentControl, StreamingResumesAfterAnAbortDuringAJob) {
  auto control = open("probe:slow_config"); // configure parks, acquire streams
  auto [configure_done, configured] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(1, centered(2e9), std::move(configure_done)); // a configure that parks on the first abort
  ASSERT_TRUE(eventually([&] { return probe.configures == 1; }));
  control->abort(1); // the client that owns the running configure vanishes; its abort marks the running job aborted
  auto const result = configured.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, RFBENCH_ERROR_ABORTED);

  // No further job is queued now, so nothing would clear the aborted-job flag if the scheduler let it stick: a subscriber must still
  // stream. The old bug refused every later round ABORTED and spun the control thread, leaving the queue forever empty.
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest);
  ASSERT_NE(queue, nullptr);
  ASSERT_TRUE(eventually([&] { return queue->next(500ms).result != nullptr; }, 5s)) << "an abort during a job left the scheduler refusing to stream";
  control->close();
}

TEST(InstrumentControl, ClosesWhileACallRunsAndAbortsComeFromOtherThreads) {
  for(int round = 0; round < 5; ++round) {
    std::vector<LifecycleState> states; // the listener runs on the control thread, then on the closing thread
    auto control = open("probe:blocking", [&](LifecycleState state) { states.push_back(state); });
    auto [configure_done, configured] = promised<RfbenchSpectrumSettings>();
    control->spectrum()->configure(1, centered(2e9), std::move(configure_done));
    auto [queued_done, queued] = promised<rfbench::SpectrumLimits>();
    control->spectrum()->limits(2, std::move(queued_done));
    auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 100); // closing ends the queue's sweeps
    ASSERT_TRUE(eventually([&] { return probe.configures == 1; }));
    std::atomic<bool> stop = false;
    std::vector<std::jthread> aborters;
    for(rfbench::ClientId client = 0; client < 4; ++client) {
      aborters.emplace_back([&, client] {
        while(!stop) {
          control->abort();
          control->abort(client);
        }
      });
    }
    control->close();
    stop = true;
    aborters.clear();
    EXPECT_EQ(configured.get().error().status, RFBENCH_ERROR_ABORTED);
    queued.wait(); // it ran, when the aborters ended the configure before close, or close refused it
    EXPECT_EQ(control->state(), LifecycleState::closed);
    EXPECT_EQ(states.back(), LifecycleState::closed);
    auto [late_done, late] = promised<rfbench::SpectrumLimits>();
    control->spectrum()->limits(0, std::move(late_done));
    EXPECT_FALSE(late.get().has_value()) << "a closed instrument refuses requests";
  }
}

TEST(InstrumentControl, DestructionEndsABlockingSweepAndItsWaiters) {
  auto control = open("probe:blocking");
  auto [waiting_done, waiting] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 10s, std::move(waiting_done));
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::streaming; }));
  control.reset();
  EXPECT_EQ(waiting.get().error().status, RFBENCH_ERROR_ABORTED);
}

TEST(InstrumentControl, SweepingForSubscribersIsNotBusy) {
  auto control = open("sim:spectrum");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest);
  ASSERT_TRUE(eventually([&] { return control->state() == LifecycleState::streaming; }));
  control->spectrum()->remove_subscriber(queue);
  EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));
}

TEST(InstrumentControl, SubscribersGetTheSameTracesUntilTheyUnsubscribe) {
  auto control = open("sim:spectrum");
  auto const first_queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  auto const second_queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  Collected first(first_queue, 1000);
  Collected second(second_queue);
  ASSERT_TRUE(eventually([&] { return second.count >= 5; }));
  control->spectrum()->remove_subscriber(second_queue);
  second.stop();
  std::size_t const second_count = second.count;
  ASSERT_TRUE(eventually([&] { return first.count >= second_count + 5; }));
  control->spectrum()->remove_subscriber(first_queue);
  first.stop();
  std::size_t const first_count = first.count;
  EXPECT_TRUE(eventually([&] { return control->state() == LifecycleState::open; }));
  EXPECT_EQ(first.count, first_count);
  EXPECT_EQ(second.count, second_count);
  std::scoped_lock const lock{first.mutex, second.mutex};
  for(ResultPointer const &trace : second.traces) {
    EXPECT_NE(std::ranges::find(first.traces, trace), first.traces.end()) << "both get the same object";
  }
}

TEST(InstrumentControl, AConfigureBetweenTracesTakesEffectAndStaleTracesAreDropped) {
  auto control = open("probe:stale");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  Collected collected(queue, 1000);
  ASSERT_TRUE(eventually([&] { return collected.count >= 2; }));
  auto [done, applied] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(0, centered(2e9), std::move(done));
  EXPECT_EQ(applied.get()->settings_generation, 2U);
  ASSERT_TRUE(eventually([&] {
    std::scoped_lock const lock{collected.mutex};
    return std::ranges::count_if(collected.traces, [](ResultPointer const &trace) { return trace->header.settings_generation == 2; }) >= 5;
  }));
  control->spectrum()->remove_subscriber(queue);
  collected.stop();
  std::scoped_lock const lock{collected.mutex};
  for(ResultPointer const &trace : collected.traces) {
    EXPECT_NE(trace->levels().front(), stale_marker) << "the trace of the old generation never reached the subscriber";
    if(trace->header.settings_generation == 2) {
      EXPECT_EQ(trace->spectrum()->start_hz, 2e9 - 1e6);
    }
  }
  EXPECT_EQ(probe.stale_traces, 1) << "the driver did produce one stale trace, and the engine dropped it";
}

TEST(InstrumentControl, AnAcquireWhileSubscribedGetsTheNextTraceOfTheSweep) {
  auto control = open("probe:plain");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  Collected collected(queue, 1000);
  ASSERT_TRUE(eventually([&] { return collected.count >= 2; }));
  auto [done, acquired] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 5s, std::move(done));
  auto const trace = acquired.get();
  ASSERT_TRUE(trace.has_value());
  bool const shared = eventually([&] {
    std::scoped_lock const lock{collected.mutex};
    return std::ranges::find(collected.traces, *trace) != collected.traces.end();
  });
  control->spectrum()->remove_subscriber(queue);
  EXPECT_TRUE(shared) << "the sweep that answered the acquire published the same object to the queue";
}

TEST(InstrumentControl, AnAcquireWithoutSubscribersSweepsOnceOrTimesOut) {
  auto sim = open("sim:spectrum");
  auto [sim_done, sim_trace] = promised<ResultPointer>();
  sim->spectrum()->acquire(0, 5s, std::move(sim_done));
  ASSERT_TRUE(sim_trace.get().has_value());
  EXPECT_TRUE(eventually([&] { return sim->state() == LifecycleState::open; }));
  auto silent = open("probe:silent");
  auto [silent_done, silent_trace] = promised<ResultPointer>();
  silent->spectrum()->acquire(0, 300ms, std::move(silent_done));
  EXPECT_EQ(silent_trace.get().error().status, RFBENCH_ERROR_TIMEOUT);
}

// The disconnected instrument's refusals and the on_state notification moved to ut_lifecycle: the transition table's disconnected
// rows and the Engine class scenarios cover them.

TEST(InstrumentControl, DeviceSettingsQueueLikeOtherRequests) {
  auto control = open("sim:spectrum");
  auto [described_done, described] = promised<std::vector<rfbench::SettingDescriptor>>();
  control->device_settings()->describe(0, std::move(described_done));
  EXPECT_EQ(described.get()->size(), 8U);
  auto [read_done, read] = promised<rfbench::Value>();
  control->device_settings()->get(0, "sim.noise_figure_db", std::move(read_done));
  EXPECT_EQ(read.get()->number, 0.0);
  auto [set_done, set] = promised<rfbench::Value>();
  control->device_settings()->set(0, "sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 10.0}, std::move(set_done));
  EXPECT_EQ(set.get()->number, 10.0);
  auto [refused_done, refused] = promised<rfbench::Value>();
  control->device_settings()->set(0, "sim.temperature_c", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 10.0}, std::move(refused_done));
  EXPECT_EQ(refused.get().error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(InstrumentControl, ChangingADeviceSettingStartsANewGenerationOfTheSweep) {
  auto control = open("sim:spectrum");
  auto [before_done, before] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->settings(0, std::move(before_done));
  std::uint64_t const generation = before.get()->settings_generation;
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  ASSERT_TRUE(eventually([&] {
    auto const delivery = queue->next(5s);
    return delivery.result != nullptr && delivery.result->header.settings_generation == generation;
  }));
  auto [set_done, set] = promised<rfbench::Value>();
  control->device_settings()->set(0, "sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 10.0}, std::move(set_done));
  ASSERT_TRUE(set.get().has_value());
  auto const fresh = take_fresh(queue, 3); // traces taken before the set are dropped, so these carry the new generation
  ASSERT_EQ(fresh.size(), 3U);
  for(ResultPointer const &trace : fresh) {
    EXPECT_EQ(trace->header.settings_generation, generation + 1) << "no trace of the old generation arrives after the set answered";
  }
  control->spectrum()->remove_subscriber(queue);
}

TEST(InstrumentControl, UpdateSettingsAppliesAModificationOfTheSettingsItRead) {
  auto control = open("probe:plain");
  auto [setup_done, setup] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(0, centered(2e9), std::move(setup_done));
  ASSERT_TRUE(setup.get().has_value());
  auto [done, applied] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->update_settings(
      0,
      [](RfbenchSpectrumSettings const &current) {
        auto change = rfbench::make_spectrum_settings();
        change.center_hz = current.center_hz + 1e6;
        change.span_hz = current.span_hz;
        change.fields = RFBENCH_SPECTRUM_FREQUENCY;
        return change;
      },
      std::move(done));
  auto const result = applied.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->center_hz, 2e9 + 1e6);
  auto [read_done, read] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->settings(0, std::move(read_done));
  EXPECT_EQ(read.get()->center_hz, 2e9 + 1e6);
}

TEST(InstrumentControl, UpdateSettingsKeepsTheSettingsWhenModifyAsksForNothing) {
  auto control = open("probe:plain");
  auto [done, applied] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->update_settings(0, [](RfbenchSpectrumSettings const &) { return std::optional<RfbenchSpectrumSettings>{}; }, std::move(done));
  auto const result = applied.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->center_hz, 1e9);
  EXPECT_NE(result->fields & RFBENCH_SPECTRUM_TRACE_MODE, 0U);
}

TEST(InstrumentControl, DeviceSettingsOfAnInstrumentThatHasNoneAreUnsupported) {
  auto control = open("probe:plain");
  // the instance lookup is the UNSUPPORTED answer now: a class the instrument lacks has no controller at all
  EXPECT_EQ(control->device_settings(), nullptr);
  EXPECT_EQ(control->device_settings(1), nullptr);
}

TEST(InstrumentControl, EveryInstrumentHasTheTraceModesAndReportsTheOneSet) {
  auto control = open("probe:plain");
  auto [limits_done, limits] = promised<rfbench::SpectrumLimits>();
  control->spectrum()->limits(0, std::move(limits_done));
  auto const read = limits.get();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->limits.trace_modes, 0xFU);
  EXPECT_NE(read->limits.fields & RFBENCH_SPECTRUM_TRACE_MODE, 0U);
  EXPECT_EQ(read->limits.average_count.max, 1000.0);
  auto const traces = traces_in_mode(*control, RFBENCH_TRACE_AVERAGE, 7, 1);
  ASSERT_EQ(traces.size(), 1U);
  EXPECT_EQ(traces[0]->spectrum()->applied.trace_mode, RFBENCH_TRACE_AVERAGE);
  EXPECT_EQ(traces[0]->spectrum()->applied.average_count, 7U);
  auto [settings_done, settings] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->settings(0, std::move(settings_done));
  EXPECT_EQ(settings.get()->trace_mode, RFBENCH_TRACE_AVERAGE);
  auto bad = rfbench::make_spectrum_settings();
  bad.fields = RFBENCH_SPECTRUM_TRACE_MODE;
  bad.trace_mode = RFBENCH_TRACE_AVERAGE;
  bad.average_count = 0;
  auto [bad_done, refused] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(0, bad, std::move(bad_done));
  EXPECT_EQ(refused.get().error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(InstrumentControl, MaxHoldKeepsTheHighestAndMinHoldTheLowestLevel) {
  auto control = open("probe:wave");
  auto const highest = traces_in_mode(*control, RFBENCH_TRACE_MAX_HOLD, 1, 4);
  ASSERT_EQ(highest.size(), 4U);
  for(std::size_t index = 1; index < highest.size(); ++index) {
    EXPECT_EQ(highest[index]->levels().front(), -10.0F);
  }
  auto const lowest = traces_in_mode(*control, RFBENCH_TRACE_MIN_HOLD, 1, 4);
  ASSERT_EQ(lowest.size(), 4U);
  for(std::size_t index = 1; index < lowest.size(); ++index) {
    EXPECT_EQ(lowest[index]->levels().front(), -20.0F);
  }
}

TEST(InstrumentControl, AverageIsTheMeanPowerAndNotSettledUntilTheCountIsIn) {
  auto control = open("probe:wave");
  auto const traces = traces_in_mode(*control, RFBENCH_TRACE_AVERAGE, 2, 3);
  ASSERT_EQ(traces.size(), 3U);
  EXPECT_NE(traces[0]->header.flags & RFBENCH_RESULT_NOT_SETTLED, 0U);
  EXPECT_EQ(traces[1]->header.flags & RFBENCH_RESULT_NOT_SETTLED, 0U);
  EXPECT_NEAR(traces[1]->levels().front(), 10.0 * std::log10(0.055), 0.01); // (10^-1 + 10^-2) / 2, whichever came first
}

TEST(InstrumentControl, TheSubscribersSeeTheBufferTheDriverWrote) {
  auto control = open("probe:plain");
  auto [done, acquired] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 5s, std::move(done));
  auto const trace = acquired.get();
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(static_cast<void const *>((*trace)->levels().data()), probe.buffer.load()) << "no copy between the driver and the consumer";
  EXPECT_EQ((*trace)->levels().size(), probe_points);
}

TEST(InstrumentControl, AnExhaustedPoolDropsTracesAndTellsTheSubscribersWithGap) {
  auto control = open("probe:plain", nullptr, 8008 + 2 * 88); // the first block and two of the probe's eleven points
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 1000);
  std::vector<ResultPointer> held; // the reader keeps every trace it gets, so it uses the pool up
  ASSERT_TRUE(eventually([&] {
    if(auto const delivery = queue->next(50ms); delivery.result != nullptr) {
      held.push_back(delivery.result);
    }
    return held.size() >= 3;
  })) << "the producer never waits for the pool";
  std::size_t const stuck_at = held.size();
  std::this_thread::sleep_for(100ms); // several of the pool's retry pauses
  EXPECT_TRUE(queue->next(0ns).result == nullptr) << "with every block held by the subscriber the traces stop";
  EXPECT_EQ(held.size(), stuck_at);
  auto [done, applied] = promised<RfbenchSpectrumSettings>(); // a request runs between the drops
  control->spectrum()->configure(0, centered(2e9), std::move(done));
  EXPECT_TRUE(applied.get().has_value()) << "an exhausted pool does not block the producer, the control thread keeps running";
  held.clear(); // the blocks go back and the producer can sweep again
  EXPECT_TRUE(eventually([&] {
    auto const delivery = queue->next(200ms);
    if(delivery.result == nullptr) {
      return false;
    }
    held.push_back(delivery.result);
    return (delivery.result->header.flags & RFBENCH_RESULT_GAP) != 0U;
  })) << "the dropped traces arrive as a GAP";
  control->spectrum()->remove_subscriber(queue);
}

TEST(InstrumentControl, AQueueSubscriberGetsResultsAndTheInstrumentSweepsForIt) {
  auto control = open("probe:plain");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest);
  auto const delivery = queue->next(5s);
  ASSERT_TRUE(delivery.result != nullptr) << "the queue keeps the instrument sweeping";
  EXPECT_EQ(delivery.result->levels().size(), probe_points);
  EXPECT_EQ(delivery.result->header.capability_id, RFBENCH_SPECTRUM_V1);
  control->spectrum()->remove_subscriber(queue);
}

TEST(InstrumentControl, ASettingsGenerationChangeRestartsAHold) {
  auto control = open("probe:plain");
  auto const held = traces_in_mode(*control, RFBENCH_TRACE_MIN_HOLD, 1, 3);
  ASSERT_EQ(held.size(), 3U);
  EXPECT_EQ(held[2]->levels().front(), held[0]->levels().front()); // the first sweep stays the lowest
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 1000);
  auto [done, applied] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(0, centered(2e9), std::move(done));
  ASSERT_TRUE(applied.get().has_value());
  auto const fresh = take_fresh(queue, 6);
  control->spectrum()->remove_subscriber(queue);
  ASSERT_EQ(fresh.size(), 6U);
  float const restarted = fresh.back()->levels().front();
  EXPECT_GT(restarted, held[0]->levels().front()) << "the hold began again with the sweep after the change";
  EXPECT_EQ(fresh.back()->header.settings_generation, 2U);
}

// The cadence of the spectrum derived from IQ, through the pool, the control thread and a lossless queue, on a plan whose FFT batch
// covers a full 1/30 s of samples — as on the hardware cadence test, at a rate the simulator still synthesizes beside the engine's work:
// a trace's DSP and synthesis must not outlast the samples it paces on.
TEST(InstrumentControl, TheHeavyDerivedPlanKeepsAboutThirtyTracesASecond) {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
  GTEST_SKIP() << "a sanitizer changes the speed of every thread and of the simulated synthesis";
#endif
  auto opened = rfbench::Instrument::open("sim:iq");
  ASSERT_TRUE(opened.has_value());
  auto const iq = opened->iq();
  ASSERT_TRUE(iq.has_value());
  RfbenchIqSettings rate = rfbench::make_iq_settings();
  rate.fields = RFBENCH_IQ_SAMPLE_RATE;
  rate.sample_rate_hz = 15e6;
  ASSERT_TRUE(iq->configure(rate).has_value());
  auto control = std::make_shared<rfbench::InstrumentControl>(*std::move(opened)); // shared: a hung instrument must pin itself
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
  request.center_hz = 1e9;
  request.span_hz = 6e6;
  request.points = 1024;
  std::promise<std::expected<RfbenchSpectrumSettings, rfbench::Error>> configured;
  control->spectrum()->configure(0, request, [&](auto result) { configured.set_value(std::move(result)); });
  auto const applied = configured.get_future().get();
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 4096);
  std::atomic<bool> stop = false;
  std::atomic<std::size_t> count = 0; // the reader counts, the main thread reads the count mid-run
  std::thread reader([&] {
    while(!stop) {
      if(auto const delivery = queue->next(50ms); delivery.result != nullptr) {
        ++count;
      }
    }
  });
  std::this_thread::sleep_for(1s); // the stream starts and the first traces run
  std::size_t const before = count;
  std::this_thread::sleep_for(3s);
  stop = true;
  reader.join();
  control->spectrum()->remove_subscriber(queue);
  double const per_second = static_cast<double>(count - before) / 3.0;
  EXPECT_GE(per_second, 26.0) << "the traces fell below their 1/30 s pace";
  EXPECT_LE(per_second, 32.0);
}

// A failed round pauses its stream for the retry pause; the scheduler must sleep through the pause instead of spinning on the
// live queue with nothing to do (independent review of S5c, finding 1).
TEST(InstrumentControl, TheSchedulerSleepsThroughAFailedRoundPause) {
  auto control = open("probe:failing");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 8);
  ASSERT_TRUE(eventually([&] { return probe.device_failures.load() > 0; })) << "the failing probe never answered a round with DEVICE";
  std::this_thread::sleep_for(50ms); // the pause after the failed round begins
  std::uint64_t const before = control->scheduler_passes();
  std::this_thread::sleep_for(500ms); // most of the pause: the scheduler can get nothing done for this stream in it
  auto const during = control->scheduler_passes() - before;
  EXPECT_LT(during, 100U) << "the control thread spun through the pause after a failed round";
  EXPECT_TRUE(queue->next(0ns).result == nullptr) << "the failing probe delivered a trace";
  control->spectrum()->remove_subscriber(queue);
  control->close();
}

// An acquire that arrives while the stream is in that pause must not be lost in the scheduler's sleep: it is answered by its
// own timeout, and the stream resumes when the pause ends (independent review of S5c, finding 1).
TEST(InstrumentControl, AnAcquireArrivingInAFailedRoundPauseIsAnswered) {
  auto control = open("probe:failing");
  auto [first_done, first] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 30s, std::move(first_done)); // this round runs, fails with DEVICE and starts the pause
  auto const refused = first.get();
  ASSERT_FALSE(refused.has_value());
  auto [second_done, second] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 300ms, std::move(second_done)); // arrives in the pause, when the scheduler sleeps on nothing
  ASSERT_EQ(second.wait_for(5s), std::future_status::ready) << "the acquire arriving in the pause was never answered";
  EXPECT_EQ(second.get().error().status, RFBENCH_ERROR_TIMEOUT) << "the paused stream answered something but its own timeout";
  control->close();
}

// The hang verdict belongs to the watched call alone. The seam hook stands in the watchdog's gap — the gap is where the verdict
// races the round ending and the queued configure taking its place — so the race is not a guess of the sleep's timing: when the
// hook returns, a fresh call runs with the old call's deadline long passed, and only the watched call's ID can save it
// (independent review of S5c finding 6, second review finding 3).
TEST(InstrumentControl, AVerdictOnAnEndedCallMissesTheCallThatFollowedIt) {
  auto control = open("probe:parking");
  auto const queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::lossless, 8);
  ASSERT_TRUE(eventually([&] { return probe.acquire_parked_at.load() != 0; })) << "the round never reached the held acquire";
  auto [done, applied] = promised<RfbenchSpectrumSettings>(); // the round is watched with the watchdog floor, one second
  control->spectrum()->configure(0, centered(2e9), std::move(done));
  std::promise<void> gap_walked;
  auto walked = gap_walked.get_future();
  bool configure_running = false;
  bool hook_walked = false;            // a vetoed verdict re-arms the loop: the seam runs on the watchdog thread once, its second pass would throw
  control->set_watchdog_gap_hook([&] { // the watchdog's thread, once the parked round's deadline has passed
    if(hook_walked) {
      return;
    }
    hook_walked = true;
    release_probe_call(probe.release_acquire);                                             // the watched round returns...
    configure_running = eventually([&] { return probe.configure_parks.load() > 0; }, 10s); // ...and its successor reaches the driver
    gap_walked.set_value(); // the verdict comes after this hook, with the successor still running
  });
  ASSERT_EQ(walked.wait_for(30s), std::future_status::ready) << "the watchdog never reached the gap of the expired round";
  EXPECT_TRUE(configure_running) << "the queued configure never reached the driver";
  EXPECT_NE(control->state(), LifecycleState::hung) << "the verdict on the ended round landed on the configure that followed it";
  release_probe_call(probe.release_configure);
  auto const outcome = applied.get();
  EXPECT_TRUE(outcome.has_value()) << "the configure that should have completed was answered by a hang instead";
  control->set_watchdog_gap_hook(nullptr);
  control->spectrum()->remove_subscriber(queue);
  control->close();
}

// The other verdict race: in the gap the round bought itself a fresh deadline with extend_watchdog and still runs. The verdict
// belongs to the deadline it watched, not only to the call ID, or an extending round would hang the instrument (second
// independent review of S5c, finding 6).
TEST(InstrumentControl, AVerdictOnAnExpiredDeadlineMissesACallThatBoughtMoreRoom) {
  auto control = open("probe:overrun");
  auto [done, acquired] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 30s, std::move(done)); // the round parks in the acquire, past the floor of its slice
  ASSERT_TRUE(eventually([&] { return probe.acquire_parked_at.load() != 0; })) << "the round never reached the held acquire";
  std::promise<void> gap_walked;
  auto walked = gap_walked.get_future();
  bool settings_running = false;
  bool hook_walked = false; // as above: the seam runs once, a second pass of this hook would throw on the watchdog thread
  control->set_watchdog_gap_hook([&] {
    if(hook_walked) {
      return;
    }
    hook_walked = true;
    release_probe_call(probe.release_acquire); // the round returns a stale trace and extends its deadline for the settings
    settings_running = eventually([&] { return probe.settings_parks.load() > 0; }, 10s); // read-back it makes inside the same call
    gap_walked.set_value();
  });
  ASSERT_EQ(walked.wait_for(30s), std::future_status::ready) << "the watchdog never reached the gap of the expired round";
  EXPECT_TRUE(settings_running) << "the round never reached its settings read-back";
  EXPECT_NE(control->state(), LifecycleState::hung) << "the verdict landed on a call whose deadline its round had extended";
  release_probe_call(probe.release_settings);
  auto const trace = acquired.get(); // the round passes, the next one delivers the fresh trace to the waiting acquire
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_NE(control->state(), LifecycleState::hung);
  control->set_watchdog_gap_hook(nullptr);
  control->close();
}

// A driver whose sweep start is slow declares a start in its table: the engine runs it as a wrapped call of its own, measured
// with a call's budget, so a start that outlives the watchdog floor does not hang a healthy instrument, and the configure that
// halts the sweep asks for a fresh start before the next round (second independent review of S5c, finding 1).
TEST(InstrumentControl, ASlowSweepStartGetsItsOwnCallBudget) {
  auto control = open("probe:slow_start");
  auto [done, acquired] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 30s, std::move(done)); // the round begins with the driver's start, which the test holds
  ASSERT_TRUE(eventually([&] { return probe.starts.load() > 0; })) << "the round never began with the driver's start call";
  auto const started_at = std::chrono::steady_clock::now();
  EXPECT_TRUE(eventually([&] { return std::chrono::steady_clock::now() >= started_at + 1200ms; }, 2s)) << "the clock stopped";
  EXPECT_NE(control->state(), LifecycleState::hung) << "the watchdog floor hung a start timed with its own call budget";
  release_probe_call(probe.release_start);
  auto const trace = acquired.get();
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  control->close();
}

// A driver that halted its sweep — in a configure or a settings read, which is every real halt of a driver that declares a
// start — gets a fresh start call before the engine's next round (second independent review of S5c, finding 1).
TEST(InstrumentControl, ASettingsChangeAsksTheDriverForAFreshSweepStart) {
  auto control = open("probe:slow_start");
  auto [done, acquired] = promised<ResultPointer>();
  control->spectrum()->acquire(0, 30s, std::move(done));
  ASSERT_TRUE(eventually([&] { return probe.starts.load() > 0; })) << "the round never began with the driver's start call";
  release_probe_call(probe.release_start); // this start, and every start after it, answers at once
  ASSERT_TRUE(acquired.get().has_value());
  auto [cdone, configured] = promised<RfbenchSpectrumSettings>();
  control->spectrum()->configure(0, centered(2e9), std::move(cdone));
  ASSERT_TRUE(configured.get().has_value());
  auto [a2, second] = promised<ResultPointer>(); // the next round must begin with a fresh start call again
  control->spectrum()->acquire(0, 30s, std::move(a2));
  ASSERT_TRUE(second.get().has_value());
  EXPECT_GE(probe.starts.load(), 2) << "the configure did not ask the driver to start the sweep again";
  control->close();
}
