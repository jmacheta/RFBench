#include "acquire_schedule.hpp"
#include "fake_device.hpp"
#include "frame_check.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::device::fake;
using namespace std::chrono_literals;

TEST(DeviceRunner, ARunnerEmitsTheSchemaOnStart) {
  Harness harness;
  harness.dev->schema_fn = [] { return labeled("fake one"); };
  harness.dev->read_fn = [](std::span<Id const>, Progress &) -> Result<Values> { return Values{{Id{"level"}, Value{-30.0}}}; };

  harness.start();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("schema") >= 1; }));
  auto const event = harness.rec->last("schema");
  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->text, "fake one");
  EXPECT_EQ(event->number, 1U);
  ASSERT_EQ(event->values.size(), 1);
  EXPECT_EQ(event->values[0].first, "level");
  EXPECT_NE(event->thread, std::this_thread::get_id());
  EXPECT_EQ(harness.rec->count("closed"), 0U);
}

TEST(DeviceRunner, AnAcquireStartedEventComesBeforeEveryAcquireCall) {
  Harness harness;
  harness.dev->acquire_fn = [](Sink &) -> Result<void> { return {}; };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  // The runner sets its deadline after the call, so the clock moves until the second call arrives.
  auto const end = std::chrono::steady_clock::now() + 30s;
  while(harness.acquire_calls() < 2 && std::chrono::steady_clock::now() < end) {
    harness.clock.advance(1s);
    std::this_thread::sleep_for(20ms);
  }
  ASSERT_GE(harness.acquire_calls(), 2);

  // The owner times its frames against the start of the call.
  auto const begins = harness.rec->of("acquire_begin");
  auto const acquires = harness.rec->of("acquire");
  ASSERT_EQ(begins.size(), acquires.size());
  for(std::size_t i = 0; i < acquires.size(); ++i) {
    EXPECT_LT(harness.rec->index_of("acquire_begin", i), harness.rec->index_of("acquire", i));
  }
}

TEST(DeviceRunner, AWriteDuringAcquirePausesItAndEmitsValuesBeforeDone) {
  Harness harness;
  harness.acquire_loop();
  harness.dev->schema_fn = [] {
    Schema schema;
    schema.parameters.push_back(Parameter{.id = "written"});
    return schema;
  };
  harness.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> {
    WriteReport report;
    report.results.push_back(WriteResult{.id = "written", .outcome = Outcome::applied, .value = 2.0, .message = ""});
    report.changed = {{Id{"of_the_old_mode"}, Value{1.0}}, {Id{"written"}, Value{2.0}}};
    report.settings_sequence = 5;
    return report;
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->write(Values{{Id{"written"}, Value{2.0}}}, [rec = harness.rec](Result<WriteReport> result) {
    rec->add(Entry{.kind = "done_write", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  auto const stop = harness.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause");
  // The watch's own read produced the first values event.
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

// The device took the change and the reply was lost.
TEST(DeviceRunner, AFailedWriteEmitsWhatThePluginHoldsNowBeforeDone) {
  Harness harness;
  std::atomic<bool> output{false};
  Code code = Code::timeout;
  harness.dev->read_fn = [&output](std::span<Id const>, Progress &) -> Result<Values> { return Values{{Id{"output"}, Value{output.load()}}}; };
  harness.dev->write_fn = [&output, &code](Values const &, Progress &) -> Result<WriteReport> {
    output = true;
    return std::unexpected(Error{.code = code, .message = "no reply", .id = "output"});
  };
  harness.start();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("schema") >= 1; }));
  auto const write = [&harness] {
    harness.runner->write(Values{{Id{"output"}, Value{true}}}, [rec = harness.rec](Result<WriteReport> result) {
      rec->add(Entry{.kind = "done_write", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
    });
  };

  write();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  // the failed write may have switched the mode
  ASSERT_EQ(harness.rec->count("schema"), 2U);
  EXPECT_LT(harness.rec->index_of("schema", 1), harness.rec->index_of("done_write", 0));
  EXPECT_EQ(std::get<bool>(harness.rec->last("schema")->values.at(0).second), true);

  code = Code::disconnected; // a device that is gone is not asked
  write();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("closed") >= 1; }));
  EXPECT_EQ(harness.rec->count("done_write"), 2U);
  EXPECT_EQ(harness.rec->count("schema"), 2U);
}

TEST(DeviceRunner, ASchemaIsSentWithoutValuesWhenTheirReadFails) {
  Harness harness;
  std::atomic<int> reads{0};
  harness.dev->read_fn = [&reads](std::span<Id const>, Progress &) -> Result<Values> {
    if(++reads == 2) {
      return std::unexpected(Error{.code = Code::timeout, .message = "settling", .id = ""});
    }
    return Values{};
  };
  harness.dev->schema_fn = [&reads] { return labeled(reads == 0 ? "before" : "after"); };
  harness.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> { return WriteReport{.schema_changed = true}; };
  harness.start();
  harness.runner->write({}, [&harness](auto const &) { harness.rec->add(Entry{.kind = "done_write"}); });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  ASSERT_EQ(harness.rec->count("schema"), 2U);
  EXPECT_EQ(harness.rec->last("schema")->text, "after");
}

TEST(DeviceRunner, CommandsQueueWhileBusyAndBusyCarriesTheExpectedEnd) {
  Harness harness;
  auto const expected_end = SteadyTime{} + 600s;
  std::atomic<int> acquires{0};
  Recorder *rec = harness.rec.get();
  harness.dev->acquire_fn = [expected_end, &acquires, rec](Sink &sink) -> Result<void> {
    if(++acquires == 1) {
      sink.busy_until(expected_end, "scanning");
      StopReason reason = StopReason::none;
      while((reason = sink.stop_requested()) == StopReason::none) {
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
    report.results.push_back(WriteResult{.id = "x", .outcome = Outcome::applied, .value = 1.0, .message = ""});
    report.settings_sequence = 2;
    return report;
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.runner->write(Values{{Id{"x"}, Value{1.0}}}, [rec = harness.rec](Result<WriteReport>) { rec->add(Entry{.kind = "done_write"}); });

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 2; }));
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_write") >= 1; }));
  auto const stop = harness.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause"); // the queued command paused the deaf acquire
  auto const busy_end = harness.rec->last("busy");
  ASSERT_TRUE(busy_end.has_value());
  EXPECT_FALSE(busy_end->time.has_value());
  auto const entries = harness.rec->of("busy");
  ASSERT_GE(entries.size(), 2U);
  EXPECT_TRUE(entries[0].time.has_value());
  EXPECT_EQ(*entries[0].time, expected_end);
  EXPECT_EQ(entries[0].text, "scanning");
  // only after the acquire had stopped for it
  auto const stop_at = harness.rec->index_of("stop", 0);
  auto const done_at = harness.rec->index_of("done_write", 0);
  ASSERT_LT(stop_at, done_at);
  EXPECT_LT(harness.rec->index_of("busy", 0), stop_at); // and while the device was still busy
}

TEST(DeviceRunner, ACallPastItsExpectedEndIsReportedUnresponsiveOnce) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while(!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  // The expected end is 30 s: at 35 s the call is past it but inside the 10 s grace.
  harness.clock.advance(35s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U);
  harness.clock.advance(6s); // 41 s: past expected end + 10 s
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  auto const first = harness.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, SteadyTime{} + 30s); // since: the expected end itself
  harness.clock.advance(100s);
  std::this_thread::sleep_for(150ms);                // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 1U); // once only, until a heartbeat or the return
  release = true;
}

TEST(DeviceRunner, AnUnresponsiveCallThatReturnsIsReportedResponsive) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while(!release && sink.stop_requested() == StopReason::none) {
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
    return last.has_value() && !last->time.has_value(); // nullopt: the call returned
  }));
}

TEST(DeviceRunner, AnExceptionBecomesADeviceError) {
  Harness harness;
  // The start read (empty ids) must work, or the runner would close before the queued read.
  harness.dev->read_fn = [](std::span<Id const> ids, Progress &) -> Result<Values> {
    if(!ids.empty()) {
      throw std::runtime_error("boom");
    }
    return Values{};
  };

  harness.start();
  harness.runner->read(std::vector<Id>{Id{"x"}}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("done_values")->text, "device_error"); // the runner wraps exceptions
  auto const entry = harness.rec->last("done_values");
  EXPECT_TRUE(entry->thread != std::this_thread::get_id()); // done runs on the runner thread
}

TEST(DeviceRunner, CloseDuringADeafAcquireReturnsWithin200Ms) {
  Harness harness;
  // Ignores pause and returns only on close.
  harness.dev->acquire_fn = [](Sink &sink) -> Result<void> {
    while(sink.stop_requested() != StopReason::close) {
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
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(200ms));
  auto const closed = harness.rec->last("closed");
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ(closed->text, "requested");
  EXPECT_TRUE(destroyed); // the Device is destroyed by the close
}

TEST(DeviceRunner, AcquireErrorsBackOffFromOneToTenSeconds) {
  Harness harness;
  harness.dev->acquire_fn = [&clock = harness.clock, rec = harness.rec](Sink &) -> Result<void> {
    rec->add(Entry{.kind = "at", .time = clock.now()});
    return std::unexpected(Error{.code = Code::io_error, .message = "the cable wiggled", .id = ""});
  };

  harness.start();
  harness.runner->watch();
  // The runner wakes within one 10 ms pass of a deadline: a call lands within one 200 ms step after it.
  auto const until = std::chrono::steady_clock::now() + 30s;
  while(harness.rec->count("at") < 6 && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(20ms);
    harness.clock.advance(200ms);
  }
  ASSERT_GE(harness.rec->count("at"), 6U);
  auto const starts = harness.rec->of("at");
  // 1 s, doubling while the errors repeat, capped at 10 s.
  expect_delay(*starts[1].time - *starts[0].time, 1s);
  expect_delay(*starts[2].time - *starts[1].time, 2s);
  expect_delay(*starts[3].time - *starts[2].time, 4s);
  expect_delay(*starts[4].time - *starts[3].time, 8s);
  expect_delay(*starts[5].time - *starts[4].time, 10s);
  EXPECT_GE(harness.rec->count("log"), 5U);
}

TEST(DeviceRunner, ASchemaChangeRereadsSchemaAndValues) {
  Harness harness;
  std::atomic<int> version{0};
  harness.dev->schema_fn = [&version] { return labeled("v" + std::to_string(version.load())); };
  harness.dev->read_fn = [&version](std::span<Id const>, Progress &) -> Result<Values> {
    return Values{{Id{"version"}, Value{static_cast<std::int64_t>(version.load())}}};
  };
  std::atomic<bool> changed_once{false};
  Recorder *rec = harness.rec.get();
  harness.dev->acquire_fn = [&changed_once, &version, rec](Sink &sink) -> Result<void> {
    if(!changed_once.exchange(true)) {
      ++version;             // the device's schema moved on
      sink.schema_changed(); // the runner re-reads schema and values
      rec->add(Entry{.kind = "stop", .text = "asked"});
    }
    while(sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the runner requested the pause; leave after it saw it
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("schema") >= 2; }));
  auto const schemas = harness.rec->of("schema");
  EXPECT_EQ(schemas[1].text, "v1"); // the re-read happened after the change
  ASSERT_EQ(schemas[1].values.size(), 1);
  EXPECT_TRUE(std::holds_alternative<std::int64_t>(schemas[1].values[0].second));
  EXPECT_EQ(std::get<std::int64_t>(schemas[1].values[0].second), 1);
}

TEST(DeviceRunner, APresetActionRereadsSchemaAndValues) {
  Harness harness;
  std::atomic<int> version{0};
  harness.dev->schema_fn = [&version] {
    auto schema = labeled("v" + std::to_string(version.load()));
    schema.actions = {Action{.id = "start_over", .tag = "device.preset"}, Action{.id = "other"}};
    return schema;
  };
  harness.dev->run_fn = [&version](Id const &, Values const &, Progress &) -> Result<Values> {
    if(++version == 3) {
      return std::unexpected(Error{.code = Code::timeout, .message = "halfway", .id = ""});
    }
    return Values{};
  };
  harness.start();
  for(char const *action : {"other", "start_over", "start_over"}) {
    harness.runner->run(action, {}, [&harness](auto const &) { harness.rec->add(Entry{.kind = "ran"}); });
  }
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("ran") == 3; }));
  auto const schemas = harness.rec->of("schema");
  ASSERT_EQ(schemas.size(), 3U) << "the start's, the preset's and that of the preset that failed";
  EXPECT_EQ(schemas[1].text, "v2");
  EXPECT_EQ(schemas[2].text, "v3");
}

TEST(DeviceRunner, TheLastUnwatchRequestsIdle) {
  Harness harness;
  harness.acquire_loop();

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->unwatch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("stop") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop")->text, "idle"); // the count reached 0
}

TEST(DeviceRunner, AnIdleReturnDoesNotRequestAnotherAcquire) {
  Harness harness;
  Recorder *rec = harness.rec.get();
  // Returns only when it sees idle.
  harness.dev->acquire_fn = [rec](Sink &sink) -> Result<void> {
    StopReason reason = StopReason::none;
    while((reason = sink.stop_requested()) != StopReason::idle) {
      std::this_thread::sleep_for(1ms); // a queued command alone must not end this acquire
    }
    rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.acquire_calls() >= 1; }));
  harness.runner->read({}, [rec](Result<Values>) { rec->add(Entry{.kind = "done_values"}); }); // queued while acquiring
  harness.runner->unwatch();                                                                   // idle outranks pause
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("stop") >= 1 && harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop")->text, "idle");
  std::this_thread::sleep_for(100ms);    // several runner passes
  EXPECT_EQ(harness.acquire_calls(), 1); // the extra with-idle call happens only after a pause return
}

TEST(DeviceRunner, FramesAreNumberedPerStream) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if(!sent.exchange(true)) {
      for(auto const *const stream : {"a", "a", "b"}) {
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
  for(auto const &entry : harness.rec->of("frame")) {
    got.emplace_back(entry.text, entry.number);
  }
  EXPECT_EQ(got, (std::vector<std::pair<std::string, std::uint64_t>>{{"a", 1}, {"a", 2}, {"b", 1}}));
}

TEST(DeviceRunner, AFrameReachesTheOwnerWithTheDataThePluginFilled) {
  Harness harness;
  std::atomic<float const *> filled{nullptr};
  harness.dev->schema_fn = [] {
    Schema schema;
    schema.streams.push_back(Stream{.id = "a", .channels = {"trace[1]"}});
    return schema;
  };
  harness.dev->acquire_fn = [&filled](Sink &sink) -> Result<void> {
    if(filled.load() == nullptr) {
      std::vector<float> data(1000, 1.0F);
      filled.store(data.data());
      Frame frame;
      frame.stream = "a";
      frame.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = 1000}, .unit = "Hz"};
      frame.channels.push_back(Channel{.id = "trace[1]", .unit = "dBm", .data = std::move(data)});
      sink.frame(std::move(frame));
    }
    return {};
  };
  std::atomic<float const *> delivered{nullptr};
  harness.rec->on_frame = [&delivered](Frame const &frame) { delivered.store(std::get<std::vector<float>>(frame.channels.at(0).data).data()); };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("frame") >= 1; }));
  EXPECT_EQ(delivered.load(), filled.load());
}

// `swept` also comes from another server, so it ends no build.
TEST(DeviceRunner, ACompleteFrameThatStillClaimsARunningSweepIsDropped) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->schema_fn = [] {
    Schema schema;
    schema.streams.push_back(Stream{.id = "a", .channels = {}});
    return schema;
  };
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if(!sent.exchange(true)) {
      Frame frame;
      frame.stream = "a";
      frame.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
      frame.swept = 1;
      sink.frame(frame);
      frame.swept.reset();
      sink.frame(std::move(frame));
    }
    return {};
  };
  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("frame") >= 1; }));
  EXPECT_EQ(harness.rec->count("frame"), 1);
}

TEST(DeviceRunner, ARunningSweepHasTheSequenceItsCompleteFrameTakes) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->schema_fn = [] {
    Schema schema;
    schema.streams.push_back(Stream{.id = "a", .channels = {}});
    return schema;
  };
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if(!sent.exchange(true)) {
      Frame frame;
      frame.stream = "a";
      frame.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = 2}, .unit = "Hz"};
      for(int sweep = 0; sweep < 2; ++sweep) {
        frame.complete = false;
        frame.swept = 1;
        sink.frame(frame);
        frame.complete = true;
        frame.swept.reset();
        sink.frame(frame);
      }
    }
    return {};
  };
  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->of("frame").size() >= 4; }));
  std::vector<std::uint64_t> numbers;
  for(auto const &entry : harness.rec->of("frame")) {
    numbers.push_back(entry.number);
  }
  EXPECT_EQ(numbers, (std::vector<std::uint64_t>{1, 1, 2, 2}));
}

TEST(DeviceRunner, ADeviceWatchedTwiceIsAcquiredUntilTheSecondUnwatch) {
  Harness harness;
  std::atomic<int> idles{0};
  std::atomic<int> passes{0};
  harness.dev->acquire_fn = [&](Sink &sink) -> Result<void> {
    while(sink.stop_requested() == StopReason::none) {
      ++passes;
      std::this_thread::sleep_for(1ms);
    }
    if(sink.stop_requested() == StopReason::idle) {
      ++idles;
    }
    return {};
  };
  harness.start();
  harness.runner->watch();
  harness.runner->watch();
  harness.runner->unwatch();
  int const seen = passes.load();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("acquire") >= 1; }));
  while(passes.load() < seen + 20 && idles.load() == 0) {
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_EQ(idles.load(), 0);
  harness.runner->unwatch();
  while(idles.load() == 0) {
    std::this_thread::sleep_for(1ms);
  }
}

TEST(AcquireSchedule, ErrorsDoubleTheWaitUpToTenSecondsAndAReturnStartsOver) {
  AcquireSchedule schedule;
  auto const start = std::chrono::steady_clock::time_point{} + 100s;
  for(auto const wait : {1s, 2s, 4s, 8s, 10s, 10s}) {
    schedule.started();
    schedule.failed(start);
    EXPECT_FALSE(schedule.due(start + wait - 1ms, true));
    EXPECT_TRUE(schedule.due(start + wait, true));
  }
  schedule.returned(start, false);
  EXPECT_FALSE(schedule.due(start + 999ms, true));
  EXPECT_TRUE(schedule.due(start + 1s, true));
}

TEST(AcquireSchedule, APauseIsTakenUpAtOnceAndOwesAnIdleCall) {
  AcquireSchedule schedule;
  auto const start = std::chrono::steady_clock::time_point{} + 100s;
  schedule.started();
  schedule.returned(start, false);
  EXPECT_FALSE(schedule.due(start + 1h, false)); // unwatched and nothing owed
  schedule.started();
  schedule.last_stop = StopReason::pause;
  schedule.returned(start, false);
  EXPECT_TRUE(schedule.due(start, true));
  EXPECT_TRUE(schedule.due(start, false));
}

TEST(DeviceRunner, ProgressEveryTenSecondsIsNeverUnresponsive) {
  Harness harness;
  harness.dev->run_fn = [&clock = harness.clock](Id const &, Values const &, Progress &progress) -> Result<Values> {
    for(int i = 0; i < 30; ++i) {
      std::this_thread::sleep_for(5ms);
      clock.advance(10s);
      progress.report(0.1 * static_cast<double>(i), "step"); // a heartbeat every ten seconds
    }
    return Values{};
  };

  harness.start();
  auto const operation = harness.runner->run(Id{"long"}, Values{}, [rec = harness.rec](Result<Values>) { rec->add(Entry{.kind = "done_values"}); });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U); // each report moved the expected end 30 s ahead
  EXPECT_GE(harness.rec->count("progress"), 30U);
  auto const progress = harness.rec->last("progress");
  ASSERT_TRUE(progress.has_value());
  EXPECT_EQ(progress->number, operation); // progress events carry the run id
}

TEST(DeviceRunner, BusyUntilMaxIsNeverUnresponsive) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    sink.busy_until(SteadyTime::max(), "waiting for trigger"); // deaf until an external event
    while(!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.clock.advance(10000s);
  std::this_thread::sleep_for(150ms);                // many watchdog passes over a far-past expected end
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U); // a call whose busy_until was max is never reported
  release = true;
  harness.runner->close();
  EXPECT_GE(harness.rec->count("closed"), 1U);
}

TEST(DeviceRunner, CancelOfTheRunningActionRequestsCancel) {
  Harness harness;
  Recorder *rec = harness.rec.get();
  harness.dev->run_fn = [rec](Id const &, Values const &, Progress &progress) -> Result<Values> {
    StopReason reason = StopReason::none;
    while((reason = progress.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec->add(Entry{.kind = "stop_seen", .text = stop_name(reason)});
    return std::unexpected(Error{.code = Code::cancelled, .message = "cancelled", .id = "long"});
  };
  harness.start();
  auto const operation = harness.runner->run(Id{"long"}, Values{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("run") >= 1; })); // the action is the running call
  harness.runner->cancel(operation);
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
  EXPECT_EQ(harness.rec->last("stop_seen")->text, "cancel");
  EXPECT_EQ(harness.rec->last("done_values")->text, "cancelled");
}

TEST(DeviceRunner, CancelOfAQueuedActionCompletesItAsCancelled) {
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->run_fn = [&release, rec = harness.rec](Id const &, Values const &, Progress &) -> Result<Values> {
    if(rec->count("run") == 1) { // the first action holds the runner until released
      while(!release) {
        std::this_thread::sleep_for(2ms);
      }
    }
    return Values{};
  };

  harness.start();
  auto const first = harness.runner->run(Id{"a"}, Values{}, [rec = harness.rec](Result<Values>) { rec->add(Entry{.kind = "done_first"}); });
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("run") >= 1; }));
  auto const second = harness.runner->run(Id{"b"}, Values{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_cancelled", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });
  harness.runner->cancel(second); // queued: completed as cancelled, it never reaches the device
  release = true;

  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_cancelled") >= 1; }));
  EXPECT_EQ(harness.rec->last("done_cancelled")->text, "cancelled");
  EXPECT_EQ(harness.rec->count("run"), 1U);
  // the same thread that entered the device
  EXPECT_EQ(harness.rec->last("done_cancelled")->thread, harness.rec->last("run")->thread);
  harness.runner->cancel(first); // already finished: does nothing
}

TEST(DeviceRunner, AWriteQueuedAtCloseCompletesAsCancelled) {
  Harness harness;
  harness.dev->run_fn = [](Id const &, Values const &, Progress &progress) -> Result<Values> {
    while(progress.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    return Values{};
  };
  harness.start();
  harness.runner->run(Id{"a"}, Values{}, [](Result<Values>) {});
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("run") >= 1; }));
  harness.runner->write(Values{{Id{"x"}, Value{1.0}}}, [rec = harness.rec](Result<WriteReport> result) {
    rec->add(Entry{.kind = "done_write", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });
  harness.runner->close();
  ASSERT_EQ(harness.rec->count("done_write"), 1U);
  EXPECT_EQ(harness.rec->last("done_write")->text, "cancelled");
}

TEST(DeviceRunner, ACommandQueuedByADoneThatCloseCancelledIsAnsweredToo) {
  Harness harness;
  std::atomic<bool> release{false};
  std::atomic<bool> in_write{false};
  harness.dev->write_fn = [&](Values const &, Progress &progress) -> Result<WriteReport> {
    in_write = true;
    while(!release && progress.stop_requested() != StopReason::close) {
      std::this_thread::sleep_for(1ms);
    }
    return WriteReport{};
  };
  harness.start();
  harness.runner->write({}, {});
  ASSERT_TRUE(harness.rec->wait_for([&] { return in_write.load(); }));
  std::atomic<bool> answered{false};
  harness.runner->read({}, [&](Result<Values>) { harness.runner->read({}, [&](Result<Values>) { answered = true; }); });
  harness.runner->close();
  EXPECT_TRUE(answered);
}

TEST(DeviceRunner, AnUnwatchDuringAPauseStillRequestsIdle) {
  Harness harness;
  std::atomic<int> calls{0};
  std::atomic<bool> armed{false};
  Recorder *rec = harness.rec.get();
  Harness *self = &harness; // the runner only exists once start() has run
  harness.dev->acquire_fn = [&calls, &armed, self, rec](Sink &sink) -> Result<void> {
    if(++calls == 1) {
      while(sink.stop_requested() != StopReason::pause) {
        std::this_thread::sleep_for(1ms);
      }
      while(!armed) {
        std::this_thread::sleep_for(1ms); // the test unwatches while the pause is in effect
      }
      self->runner->unwatch();
      return {};
    }
    // stop_requested() must already be idle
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
  EXPECT_EQ(harness.rec->last("second_stop")->text, "idle"); // the idle request reaches the plugin before it goes idle
}

TEST(DeviceRunner, AnEventHandlerMayCallTheRunner) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if(!sent.exchange(true)) {
      Frame frame;
      frame.stream = "a";
      sink.frame(std::move(frame));
    }
    while(sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the read the handler queued makes the runner request a pause
    }
    return {};
  };

  // The handler runs on the runner thread and may only enqueue. It is stored in the recorder, so a shared_ptr capture would leak it.
  auto const called = std::make_shared<std::atomic<bool>>(false);
  Harness *self = &harness; // the runner only exists once start() has run
  Recorder *raw = harness.rec.get();
  harness.rec->on_add = [called, self, raw](Entry const &entry) {
    if(entry.kind == "frame" && !called->exchange(true)) {
      self->runner->read({}, [raw](Result<Values>) { raw->add(Entry{.kind = "done_values"}); });
    }
  };

  harness.start();
  harness.runner->watch();
  EXPECT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; }));
}

TEST(DeviceRunner, AFailedStartClosesTheRunnerAndCommandsWaitForClose) {
  Harness harness;
  harness.dev->schema_fn = []() -> Schema { throw std::runtime_error("no identity"); }; // the very first call fails

  harness.start();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("closed") >= 1; }));
  EXPECT_EQ(harness.rec->last("closed")->text, "device_error");
  EXPECT_EQ(harness.rec->count("schema"), 0U);

  harness.runner->read(std::vector<Id>{}, [rec = harness.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : std::string{enum_name(result.error().code)}});
  });
  std::this_thread::sleep_for(100ms); // several runner passes: the command stays queued after closed(error)
  EXPECT_EQ(harness.rec->count("done_values"), 0U);
  harness.runner->close();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("done_values") >= 1; })); // cancelled by close
  EXPECT_EQ(harness.rec->last("done_values")->text, "cancelled");
  EXPECT_EQ(harness.rec->count("closed"), 1U);
}

TEST(DeviceRunner, ADisconnectedAcquireClosesTheRunner) {
  Harness harness;
  harness.dev->acquire_fn = [](Sink &) -> Result<void> {
    return std::unexpected(Error{.code = Code::disconnected, .message = "the device is gone", .id = ""});
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("closed") >= 1; }));
  EXPECT_EQ(harness.rec->last("closed")->text, "disconnected");
  EXPECT_EQ(harness.rec->count("acquire"), 1); // it is not called again after the close
}

TEST(DeviceRunner, AnAcquireCancelledByCloseIsNotLogged) {
  Harness harness;
  harness.dev->acquire_fn = [rec = harness.rec](Sink &sink) -> Result<void> {
    while(sink.stop_requested() != StopReason::close) {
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
  EXPECT_EQ(harness.rec->count("log"), 0U); // a close ends the call with Error{cancelled}; it is no failure
  EXPECT_EQ(harness.rec->last("closed")->text, "requested");
}

TEST(DeviceRunner, ABusyUntilIsTheExpectedEndTheCallIsJudgedBy) {
  // The expected end is the later of now + 30 s and the last busy_until.
  Harness harness;
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    sink.busy_until(SteadyTime{} + 100s, "scanning");
    while(!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("busy") >= 1; }));
  harness.clock.advance(105s);        // past now + 30 s, but inside the 10 s grace after the busy end
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(harness.rec->count("unresponsive"), 0U);
  harness.clock.advance(10s); // 115 s: past the busy end + 10 s
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("unresponsive") >= 1; }));
  auto const first = harness.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, SteadyTime{} + 100s); // since: the busy end the plugin reported
  release = true;
}

TEST(DeviceRunner, AnAcquireReportIsSweepProgressAndAHeartbeat) {
  // Report during acquire is sweep progress; the runner takes it as a heartbeat.
  Harness harness;
  std::atomic<bool> report_now{false};
  std::atomic<bool> release{false};
  harness.dev->acquire_fn = [&report_now, &release](Sink &sink) -> Result<void> {
    while(!release && sink.stop_requested() == StopReason::none) {
      if(report_now.exchange(false)) {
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
  EXPECT_EQ(progress->number, 0U); // acquire's progress is operation 0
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
  // The runner keeps the sequence of changed() for the values it emits with none of their own.
  Harness harness;
  harness.dev->read_fn = [](std::span<Id const>, Progress &) -> Result<Values> { return Values{{Id{"x"}, Value{1.0}}}; };
  std::atomic<bool> changed_once{false};
  harness.dev->acquire_fn = [&changed_once, rec = harness.rec](Sink &sink) -> Result<void> {
    if(!changed_once.exchange(true)) {
      sink.changed(Values{{Id{"x"}, Value{2.0}}}, 7);
      Frame started_before; // a sweep that began before the change
      started_before.stream = "a";
      started_before.settings_sequence = 6;
      sink.frame(std::move(started_before));
    }
    StopReason reason = StopReason::none;
    while((reason = sink.stop_requested()) == StopReason::none) {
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
  EXPECT_EQ(reread.number, 7U); // the read of the new watch carries the device's last sequence
  ASSERT_EQ(reread.values.size(), 1U);
  EXPECT_EQ(std::get<double>(reread.values[0].second), 1.0);
}

TEST(FrameCheck, AFrameMustFitItsAxesAndItsStream) {
  Schema schema;
  schema.streams.push_back(Stream{.id = "a", .channels = {"one", "two"}});
  Frame good;
  good.stream = "a";
  good.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = 2}, .unit = "s"};
  good.channels = {Channel{.id = "one", .unit = "", .data = std::vector<float>(2)}, Channel{.id = "two", .unit = "", .data = std::vector<float>(2)}};
  EXPECT_EQ(shape_breach_of(good), "");
  EXPECT_EQ(breach_of(good, schema), "");

  Frame frame = good;
  frame.channels[1].data = std::vector<float>(1);
  EXPECT_NE(shape_breach_of(frame), "");

  frame = good;
  frame.y = Axis{.points = std::vector<double>{1, 2, 3}, .unit = "s"};
  EXPECT_NE(shape_breach_of(frame), "");
  frame.channels[0].data = std::vector<float>(6);
  frame.channels[1].data = std::vector<float>(6);
  EXPECT_EQ(shape_breach_of(frame), "");

  auto const nan = std::numeric_limits<double>::quiet_NaN();
  frame.y->points = std::vector<double>{1, nan, 3};
  EXPECT_NE(shape_breach_of(frame), "");
  frame = good;
  frame.x.points = Grid{.start = 0, .stop = nan, .count = 2};
  EXPECT_NE(shape_breach_of(frame), "");

  frame = good;
  frame.channels[0].id = "three";
  EXPECT_NE(breach_of(frame, schema), "");
  frame = good;
  std::swap(frame.channels[0], frame.channels[1]);
  EXPECT_NE(breach_of(frame, schema), "");
  frame = good;
  frame.stream = "b";
  EXPECT_NE(breach_of(frame, schema), "");
}

TEST(DeviceRunner, AFrameOfAWrongSizeIsDroppedWhileASchemaChangeIsPending) {
  Harness harness;
  std::atomic<bool> sent{false};
  harness.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if(!sent.exchange(true)) {
      sink.schema_changed();
      Frame wrong;
      wrong.stream = "a";
      wrong.channels = {Channel{.id = "one", .unit = "", .data = std::vector<float>(1)}};
      sink.frame(std::move(wrong));
      Frame right;
      right.stream = "b";
      sink.frame(std::move(right));
    }
    while(sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    return {};
  };
  harness.start();
  harness.runner->watch();
  ASSERT_TRUE(harness.rec->wait_for([&] { return harness.rec->count("frame") >= 1; }));
  EXPECT_EQ(harness.rec->count("frame"), 1U);
}

#if defined(__cpp_contracts) && !defined(NDEBUG)
TEST(DeviceRunnerDeathTest, AFrameThatIsNotItsStreamsEndsADebugBuild) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        Harness harness;
        harness.dev->acquire_fn = [](Sink &sink) -> Result<void> {
          Frame frame;
          frame.stream = "of no schema";
          sink.frame(std::move(frame));
          return {};
        };
        harness.start();
        harness.runner->watch();
        harness.rec->wait_for([] { return false; });
      },
      "breach.empty");
}

TEST(DeviceRunnerDeathTest, ASinkCalledFromAnotherThreadEndsADebugBuild) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        Harness harness;
        harness.dev->acquire_fn = [](Sink &sink) -> Result<void> {
          std::jthread{[&sink] { sink.schema_changed(); }};
          return {};
        };
        harness.start();
        harness.runner->watch();
        harness.rec->wait_for([] { return false; });
      },
      "on_runner_thread");
}
#endif

} // namespace
