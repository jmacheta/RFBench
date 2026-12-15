// The DeviceRunner: the schema at start, the command queue, the acquire loop and its pauses and back-off, frame
// numbering, the busy and unresponsive reporting, cancel and close. All with the scripted fake Device of fake_device.hpp
// and a ManualClock.
#include "fake_device.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::device::fake;
using namespace std::chrono_literals;

TEST(DeviceRunner, ARunnerEmitsTheSchemaOnStart) {
  Harness harness;
  harness.dev->schema_fn = [] { return labeled("fake one"); };
  harness.dev->read_fn = [](std::span<const Id>, Progress &) -> Result<Values> {
    return Values{{Id{"level"}, Value{-30.0}}};
  };

  harness.start();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("schema") >= 1; }));
  auto const event = harness.rec->last("schema");
  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->text, "fake one");
  EXPECT_EQ(event->number, 1U); // the sequence starts at 1 (§8)
  ASSERT_EQ(event->values.size(), 1);
  EXPECT_EQ(event->values[0].first, "level");
  EXPECT_NE(event->thread, std::this_thread::get_id()); // events come from the runner thread (§8)
  EXPECT_EQ(harness.rec->count("closed"), 0U);                // and the runner stays open
}

TEST(DeviceRunner, AnAcquireStartedEventComesBeforeEveryAcquireCall) {
  Harness harness;
  harness.dev->acquire_fn = [](Sink &) -> Result<void> { return {}; };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  // The next acquire comes one second after one that saw no stop (§8); the runner sets that deadline after the call, so
  // the clock moves until the second call arrives.
  auto const end = std::chrono::steady_clock::now() + 5s;
  while (harness.acquire_calls() < 2 && std::chrono::steady_clock::now() < end) {
    harness.clock.advance(1s);
    std::this_thread::sleep_for(20ms);
  }
  ASSERT_GE(harness.acquire_calls(), 2);

  // The owner times its frames against the start of the call, so every acquire carries one (§8).
  auto const begins = harness.rec->of("acquire_begin");
  auto const acquires = harness.rec->of("acquire");
  ASSERT_EQ(begins.size(), acquires.size());
  for (std::size_t i = 0; i < acquires.size(); ++i) {
    EXPECT_LT(harness.rec->index_of("acquire_begin", i), harness.rec->index_of("acquire", i));
  }
}

TEST(DeviceRunner, AWriteDuringAcquirePausesItAndEmitsValuesBeforeDone) {
  Harness harness;
  harness.acquire_loop();
  harness.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> {
    WriteReport report;
    report.changed = {{Id{"written"}, Value{2.0}}};
    report.settings_sequence = 5;
    return report;
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->write(Values{{Id{"written"}, Value{2.0}}}, [rec = harness.rec](Result<WriteReport> result) {
    rec->add(Entry{.kind = "done_write", .text = result ? "ok" : code_name(result.error().code)});
  });

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  auto const stop = harness.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause"); // the acquire stopped for the command (§8)
  // values(report.changed, seq) comes before done (§8); the watch's own read produced the first values event.
  auto const values_at = harness.rec->index_of("values", 1);
  auto const done_at = harness.rec->index_of("done_write", 0);
  ASSERT_LT(values_at, done_at);
  auto const values_events = harness.rec->of("values");
  ASSERT_EQ(values_events.size(), 2U);
  ASSERT_EQ(values_events[1].values.size(), 1);
  EXPECT_EQ(values_events[1].values[0].first, "written");
  EXPECT_EQ(values_events[1].number, 5U);
  EXPECT_EQ(harness.rec->last("done_write")->text, "ok");
}

TEST(DeviceRunner, CommandsQueueWhileBusyAndBusyCarriesTheExpectedEnd) {
  Harness harness;
  auto const expected_end = SteadyTime{} + 600s;
  std::atomic<int> acquires{0};
  Recorder *rec = harness.rec.get();
  harness.dev->acquire_fn = [expected_end, &acquires, rec](Sink &sink) -> Result<void> {
    if (++acquires == 1) {
      sink.busy_until(expected_end, "scanning");
      StopReason reason = StopReason::none;
      while ((reason = sink.stop_requested()) == StopReason::none) {
        std::this_thread::sleep_for(1ms);
      }
      rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    } else {
      sink.not_busy();
    }
    return {};
  };
  harness.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> {
    WriteReport report;
    report.settings_sequence = 2;
    return report;
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.runner->write(Values{{Id{"x"}, Value{1.0}}}, [rec = harness.rec](Result<WriteReport>) {
    rec->add(Entry{.kind = "done_write"});
  });

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 2; }));
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  auto const stop = harness.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause"); // the queued command paused the deaf acquire (§8)
  // The busy event carries exactly the expected end the plugin reported (§8) and was seen while the command waited;
  // not_busy cleared it (§4.5).
  auto const busy_end = harness.rec->last("busy");
  ASSERT_TRUE(busy_end.has_value());
  EXPECT_FALSE(busy_end->time.has_value());
  auto const entries = harness.rec->of("busy");
  ASSERT_GE(entries.size(), 2U);
  EXPECT_TRUE(entries[0].time.has_value());
  EXPECT_EQ(*entries[0].time, expected_end);
  EXPECT_EQ(entries[0].text, "scanning");
  // The command reached the device only after the acquire had stopped for it (§8).
  auto const stop_at = harness.rec->index_of("stop", 0);
  auto const done_at = harness.rec->index_of("done_write", 0);
  ASSERT_LT(stop_at, done_at);
  EXPECT_LT(harness.rec->index_of("busy", 0), stop_at); // and while the device was still busy
}

TEST(DeviceRunner, ACallPastItsExpectedEndIsReportedUnresponsiveOnce) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  // The call start was a heartbeat: expected end = 30 s. At 35 s the call is past it but inside the 10 s grace: silent.
  harness.clock.advance(35s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U);
  harness.clock.advance(6s); // 41 s: past expected end + 10 s (§8)
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  auto const first = harness.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, SteadyTime{} + 30s); // since: the expected end itself (§8)
  harness.clock.advance(100s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 1U); // once only, until a heartbeat or the return (§8)
  release = true;
}

TEST(DeviceRunner, AnUnresponsiveCallThatReturnsIsReportedResponsive) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.clock.advance(45s);
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  release = true;
  ASSERT_TRUE(harness.rec->wait_for([&] {
    auto const last = harness.rec->last("unresponsive");
    return last.has_value() && !last->time.has_value(); // nullopt: the call returned (§8)
  }));
}

TEST(DeviceRunner, AnExceptionBecomesADeviceError) {
  Harness harness;
  // The start read (empty ids) must work, or the runner would close before the queued read (§8).
  harness.dev->read_fn = [](std::span<const Id> ids, Progress &) -> Result<Values> {
    if (!ids.empty()) {
      throw std::runtime_error("boom");
    }
    return Values{};
  };

  harness.start();
  harness.runner->read(std::vector<Id>{Id{"x"}}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("done_values")->text, "device_error"); // the runner wraps exceptions (§4.1)
  auto const entry = harness.rec->last("done_values");
  EXPECT_TRUE(entry->thread != std::this_thread::get_id());    // done runs on the runner thread (§8)
}

TEST(DeviceRunner, CloseDuringADeafAcquireReturnsWithin200Ms) {
  Harness harness;
  // A deaf acquire: it ignores pause and returns only on close (§4.5).
  harness.dev->acquire_fn = [](Sink &sink) -> Result<void> {
    while (sink.stop_requested() != StopReason::close) {
      std::this_thread::sleep_for(5ms);
    }
    return std::unexpected(Error{.code = Code::cancelled, .message = "closed during the scan", .id = ""});
  };
  std::atomic<bool> destroyed{false};
  harness.dev->destructor_fn = [&destroyed] { destroyed = true; };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  auto const begin = std::chrono::steady_clock::now();
  harness.runner->close();
  auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
  EXPECT_LT(elapsed_ms, 200); // close returns within 200 ms even during a deaf acquire (§8)
  auto const closed = harness.rec->last("closed");
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ(closed->text, "requested"); // closed on request (§8)
  EXPECT_TRUE(destroyed);               // the Device is destroyed by the close (§8)
}

TEST(DeviceRunner, AcquireErrorsBackOffFromOneToTenSeconds) {
  Harness harness;
  harness.dev->acquire_fn = [&clock = harness.clock, rec = harness.rec](Sink &) -> Result<void> {
    rec->add(Entry{.kind = "at", .time = clock.now()});
    return std::unexpected(Error{.code = Code::io_error, .message = "the cable wiggled", .id = ""});
  };

  harness.start();
  harness.runner->watch();
  // Turn the virtual clock until the sixth call has happened; the runner wakes within one 10 ms pass of a deadline,
  // so a call lands within one 200 ms step after it.
  auto const until = std::chrono::steady_clock::now() + 5s;
  while (harness.rec->count("at") < 6 && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(20ms);
    harness.clock.advance(200ms);
  }
  ASSERT_GE(harness.rec->count("at"), 6U);
  auto const starts = harness.rec->of("at");
  // 1 s, doubling while the errors repeat, capped at 10 s (§8).
  expect_delay(*starts[1].time - *starts[0].time, 1s);
  expect_delay(*starts[2].time - *starts[1].time, 2s);
  expect_delay(*starts[3].time - *starts[2].time, 4s);
  expect_delay(*starts[4].time - *starts[3].time, 8s);
  expect_delay(*starts[5].time - *starts[4].time, 10s);
  EXPECT_GE(harness.rec->count("log"), 5U); // each error is logged with Host::log (§8)
}

TEST(DeviceRunner, ASchemaChangeRereadsSchemaAndValues) {
  Harness harness;
  std::atomic<int> version{0};
  harness.dev->schema_fn = [&version] { return labeled("v" + std::to_string(version.load())); };
  harness.dev->read_fn = [&version](std::span<const Id>, Progress &) -> Result<Values> {
    return Values{{Id{"version"}, Value{static_cast<std::int64_t>(version.load())}}};
  };
  std::atomic<bool> changed_once{false};
  Recorder *rec = harness.rec.get();
  harness.dev->acquire_fn = [&changed_once, &version, rec](Sink &sink) -> Result<void> {
    if (!changed_once.exchange(true)) {
      ++version;             // the device's schema moved on
      sink.schema_changed(); // the runner re-reads schema and values (§4.5, §7)
      rec->add(Entry{.kind = "stop", .text = "asked"});
    }
    while (sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the runner requested the pause; leave after it saw it
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("schema") >= 2; }));
  auto const schemas = harness.rec->of("schema");
  EXPECT_EQ(schemas[1].text, "v1"); // the re-read happened after the change (§4.5)
  ASSERT_EQ(schemas[1].values.size(), 1);
  EXPECT_TRUE(std::holds_alternative<std::int64_t>(schemas[1].values[0].second));
  EXPECT_EQ(std::get<std::int64_t>(schemas[1].values[0].second), 1);
}

TEST(DeviceRunner, TheLastUnwatchRequestsIdle) {
  Harness harness;
  harness.acquire_loop();

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->unwatch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("stop") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop")->text, "idle"); // the count reached 0 (§8)
}

TEST(DeviceRunner, AnIdleReturnDoesNotRequestAnotherAcquire) {
  Harness harness;
  Recorder *rec = harness.rec.get();
  // A device that works through a pause and returns only when it sees idle.
  harness.dev->acquire_fn = [rec](Sink &sink) -> Result<void> {
    StopReason reason = StopReason::none;
    while ((reason = sink.stop_requested()) != StopReason::idle) {
      std::this_thread::sleep_for(1ms); // a queued command alone must not end this acquire
    }
    rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->read({}, [rec](Result<Values>) { rec->add(Entry{.kind = "done_values"}); }); // queued while acquiring
  harness.runner->unwatch();                                                                    // idle outranks pause (§8)
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("stop") >= 1 && harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop")->text, "idle"); // it returned on idle, not on pause
  std::this_thread::sleep_for(100ms);           // several runner passes
  EXPECT_EQ(harness.acquire_calls(), 1);              // the extra with-idle call happens only after a pause return (§8)
}

TEST(DeviceRunner, FramesAreNumberedPerStream) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if (!sent.exchange(true)) {
      for (auto const *const stream : {"a", "a", "b"}) {
        Frame frame;
        frame.stream = stream;
        sink.frame(std::move(frame));
      }
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("frame") >= 3; }));
  std::vector<std::pair<std::string, std::uint64_t>> got;
  for (auto const &entry : harness.rec->of("frame")) {
    got.emplace_back(entry.text, entry.number);
  }
  // 1, 2, ... per stream since open (§6, §8).
  EXPECT_EQ(got, (std::vector<std::pair<std::string, std::uint64_t>>{{"a", 1}, {"a", 2}, {"b", 1}}));
}

TEST(DeviceRunner, ProgressEveryTenSecondsIsNeverUnresponsive) {
  Harness harness;
  harness.dev->run_fn = [&clock = harness.clock](Id const &, Values const &, Progress &progress) -> Result<Values> {
    for (int i = 0; i < 30; ++i) {
      std::this_thread::sleep_for(5ms);
      clock.advance(10s);
      progress.report(0.1 * static_cast<double>(i), "step"); // a heartbeat every ten seconds (§8)
    }
    return Values{};
  };

  harness.start();
  auto const operation = harness.runner->run(Id{"long"}, Values{}, [rec = harness.rec](Result<Values>) {
    rec->add(Entry{.kind = "done_values"});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U); // each report moved the expected end 30 s ahead (§8)
  EXPECT_GE(harness.rec->count("progress"), 30U);
  auto const progress = harness.rec->last("progress");
  ASSERT_TRUE(progress.has_value());
  EXPECT_EQ(progress->number, operation); // progress events carry the run id (§8)
}

TEST(DeviceRunner, BusyUntilMaxIsNeverUnresponsive) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    sink.busy_until(SteadyTime::max(), "waiting for trigger"); // deaf until an external event (§4.5)
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.clock.advance(10000s);
  std::this_thread::sleep_for(150ms); // many watchdog passes over a far-past expected end
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U); // a call whose busy_until was max is never reported (§8)
  release = true;
  harness.runner->close();
  EXPECT_GE(harness.rec->count("closed"), 1U);
}

TEST(DeviceRunner, CancelOfTheRunningActionRequestsCancel) {
  Harness harness;
  Recorder *rec = harness.rec.get();
  harness.dev->run_fn = [rec](Id const &, Values const &, Progress &progress) -> Result<Values> {
    StopReason reason = StopReason::none;
    while ((reason = progress.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec->add(Entry{.kind = "stop_seen", .text = stop_name(reason)});
    return std::unexpected(Error{.code = Code::cancelled, .message = "cancelled", .id = "long"});
  };
  harness.start();
  auto const operation = harness.runner->run(Id{"long"}, Values{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("run") >= 1; })); // the action is the running call
  harness.runner->cancel(operation);
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop_seen")->text, "cancel"); // stop_requested() of the running action returned cancel (§8)
  EXPECT_EQ(harness.rec->last("done_values")->text, "cancelled");
}

TEST(DeviceRunner, CancelOfAQueuedActionCompletesItAsCancelled) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->run_fn = [&release, rec = harness.rec](Id const &, Values const &, Progress &) -> Result<Values> {
    if (rec->count("run") == 1) { // the first action holds the runner until released
      while (!release) {
        std::this_thread::sleep_for(2ms);
      }
    }
    return Values{};
  };

  harness.start();
  auto const first = harness.runner->run(Id{"a"}, Values{}, [rec = harness.rec](Result<Values>) {
    rec->add(Entry{.kind = "done_first"});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("run") >= 1; }));
  auto const second = harness.runner->run(Id{"b"}, Values{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_cancelled", .text = result ? "ok" : code_name(result.error().code)});
  });
  harness.runner->cancel(second); // queued: completed as cancelled, it never reaches the device (§8)
  release = true;

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_cancelled") >= 1; }));
  EXPECT_EQ(harness.rec->last("done_cancelled")->text, "cancelled");
  EXPECT_EQ(harness.rec->count("run"), 1U); // the second action was not run
  // done runs on the runner thread (§8): the same thread that entered the device.
  EXPECT_EQ(harness.rec->last("done_cancelled")->thread, harness.rec->last("run")->thread);
  harness.runner->cancel(first); // already finished: does nothing
}

TEST(DeviceRunner, AnUnwatchDuringAPauseStillRequestsIdle) {
  Harness harness;
  std::atomic<int> calls{0};
  std::atomic<bool> armed{false};
  Recorder *rec = harness.rec.get();
  Harness *self = &harness; // the runner only exists once start() has run; the script reads it when it executes
  harness.dev->acquire_fn = [&calls, &armed, self, rec](Sink &sink) -> Result<void> {
    if (++calls == 1) {
      while (sink.stop_requested() != StopReason::pause) {
        std::this_thread::sleep_for(1ms);
      }
      while (!armed) {
        std::this_thread::sleep_for(1ms); // the test unwatches while the pause is in effect
      }
      self->runner->unwatch();
      return {};
    }
    // The extra call: stop_requested() must already be idle before it does anything (§8).
    rec->add(Entry{.kind = "second_stop", .text = stop_name(sink.stop_requested())});
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->read({}, [](Result<Values>) {}); // the queued command makes the runner request the pause
  armed = true;
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 2; }));
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("second_stop") >= 1; }));
  EXPECT_EQ(harness.rec->last("second_stop")->text, "idle"); // the idle request reaches the plugin before it goes idle (§8)
}

TEST(DeviceRunner, AnEventHandlerMayCallTheRunner) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if (!sent.exchange(true)) {
      Frame frame;
      frame.stream = "a";
      sink.frame(std::move(frame));
    }
    while (sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the read the handler queued makes the runner request a pause
    }
    return {};
  };

  // The frame handler itself calls the runner, on the runner thread: it may only enqueue; no deadlock (§8).
  // The handler is stored in the recorder, so it holds the recorder only by raw pointer (the test's shared_ptr and the
  // runner outlive it; a strong capture here would leak the recorder).
  auto const called = std::make_shared<std::atomic<bool>>(false);
  Harness *self = &harness; // the runner only exists once start() has run; the handler reads it when it executes
  Recorder *raw = harness.rec.get();
  harness.rec->on_add = [called, self, raw](Entry const &entry) {
    if (entry.kind == "frame" && !called->exchange(true)) {
      self->runner->read({}, [raw](Result<Values>) { raw->add(Entry{.kind = "done_values"}); });
    }
  };

  harness.start();
  harness.runner->watch();
  EXPECT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
}

// Beyond the step's named list: the two closed(error) paths of §8.

TEST(DeviceRunner, AFailedStartClosesTheRunnerAndCommandsWaitForClose) {
  Harness harness;
  harness.dev->schema_fn = []() -> Schema { throw std::runtime_error("no identity"); }; // the very first call fails

  harness.start();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("closed") >= 1; }));
  EXPECT_EQ(harness.rec->last("closed")->text, "device_error");
  EXPECT_EQ(harness.rec->count("schema"), 0U); // no schema event when the start failed (§8)

  harness.runner->read(std::vector<Id>{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  std::this_thread::sleep_for(100ms); // several runner passes: the command stays queued after closed(error) (§8)
  EXPECT_EQ(harness.rec->count("done_values"), 0U);
  harness.runner->close();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; })); // cancelled by close (§8)
  EXPECT_EQ(harness.rec->last("done_values")->text, "cancelled");
  EXPECT_EQ(harness.rec->count("closed"), 1U); // closed is emitted once (§8)
}

TEST(DeviceRunner, ADisconnectedAcquireClosesTheRunner) {
  Harness harness;
  harness.dev->acquire_fn = [](Sink &) -> Result<void> {
    return std::unexpected(Error{.code = Code::disconnected, .message = "the device is gone", .id = ""});
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("closed") >= 1; }));
  EXPECT_EQ(harness.rec->last("closed")->text, "disconnected"); // disconnected closes the device (§4.6, §8)
  EXPECT_LE(harness.rec->count("acquire"), 2);                   // it is not called again after the close
}

TEST(DeviceRunner, AnAcquireCancelledByCloseIsNotLogged) {
  Harness harness;
  harness.dev->acquire_fn = [rec = harness.rec](Sink &sink) -> Result<void> {
    while (sink.stop_requested() != StopReason::close) {
      std::this_thread::sleep_for(1ms);
    }
    rec->add(Entry{.kind = "stop", .text = "close"});
    return std::unexpected(Error{.code = Code::cancelled, .message = "closed during the sweep", .id = ""});
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("acquire") >= 1; }));
  harness.runner->close();
  EXPECT_EQ(harness.rec->count("stop"), 1U);
  EXPECT_EQ(harness.rec->count("log"), 0U); // §4.1 asks for Error{cancelled} on close; it is no failure
  EXPECT_EQ(harness.rec->last("closed")->text, "requested");
}

TEST(DeviceRunner, ABusyUntilIsTheExpectedEndTheCallIsJudgedBy) {
  // device model §8: a heartbeat moves the expected end to the later of now + 30 s and the last busy_until.
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    sink.busy_until(SteadyTime{} + 100s, "scanning");
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.clock.advance(105s); // past now + 30 s, but inside the 10 s grace after the busy end
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U);
  harness.clock.advance(10s); // 115 s: past the busy end + 10 s
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  auto const first = harness.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, SteadyTime{} + 100s); // since: the busy end the plugin reported (§8)
  release = true;
}

TEST(DeviceRunner, AnAcquireReportIsSweepProgressAndAHeartbeat) {
  // device model §4.5: report during acquire is sweep progress; §8: it is a heartbeat.
  Harness harness;
  std::atomic<bool> report_now{false};
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&report_now, &release](Sink &sink) -> Result<void> {
    while (!release && sink.stop_requested() == StopReason::none) {
      if (report_now.exchange(false)) {
        sink.report(0.5, "sweeping");
      }
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.clock.advance(25s);
  report_now = true;
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("progress") >= 1; }));
  auto const progress = harness.rec->last("progress");
  ASSERT_TRUE(progress.has_value());
  EXPECT_EQ(progress->number, 0U); // acquire's progress is operation 0 (§8)
  EXPECT_EQ(progress->text, "sweeping");
  ASSERT_EQ(progress->values.size(), 1U);
  EXPECT_EQ(std::get<double>(progress->values[0].second), 0.5);
  // The report moved the expected end to 25 s + 30 s = 55 s: silent at 45 s, unresponsive past 65 s.
  harness.clock.advance(20s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U);
  harness.clock.advance(20s);
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  auto const first = harness.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, SteadyTime{} + 55s);
  release = true;
}

TEST(DeviceRunner, ASinkChangeKeepsItsSettingsSequenceForLaterReads) {
  // device model §4.5 and §8: changed emits its values with the sequence it carries; the runner keeps that sequence for
  // the values it emits with none of their own, such as the read when a watch starts.
  Harness harness;
  harness.dev->read_fn = [](std::span<const Id>, Progress &) -> Result<Values> {
    return Values{{Id{"x"}, Value{1.0}}};
  };
  std::atomic<bool> changed_once{false};
  harness.dev->acquire_fn = [&changed_once, rec = harness.rec](Sink &sink) -> Result<void> {
    if (!changed_once.exchange(true)) {
      sink.changed(Values{{Id{"x"}, Value{2.0}}}, 7);
    }
    StopReason reason = StopReason::none;
    while ((reason = sink.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("values") >= 2; }));
  EXPECT_EQ(harness.rec->of("values")[1].number, 7U);

  harness.runner->unwatch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("stop") >= 1; }));
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("values") >= 3; }));
  auto const reread = harness.rec->of("values")[2];
  EXPECT_EQ(reread.number, 7U); // the read of the new watch carries the device's last sequence (§8)
  ASSERT_EQ(reread.values.size(), 1U);
  EXPECT_EQ(std::get<double>(reread.values[0].second), 1.0);
}

} // namespace
