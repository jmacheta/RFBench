#include "hw_rsa_fixture.hpp"

namespace {

using namespace rsa_hw;
using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
namespace v = vendor;

TEST_F(RsaHardware, ARsaIsDiscovered) {
  int loads = 0;
  RsaDriver driver{[&]() -> Result<Api> {
                     ++loads;
                     return api;
                   },
                   [] { return transport::list_usb_devices(); }};
  DiscoveryContext context;
  context.usb = transport::list_usb_devices();
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "rsa:" + serial);
  EXPECT_EQ(found[0].serial, serial);
  EXPECT_TRUE(found[0].label.starts_with("Tektronix RSA")) << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(loads, 0);
}

TEST_F(RsaHardware, ARsaOpens) {
  open();
  auto const all = device->read({}, sink);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.model")), "RSA507A");
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.serial")), serial);
  // The generator and the GNSS power are what the device holds: printed, not expected off.
  std::println("[open] generator.output {}, gnss.antenna_power {}", std::get<bool>(*find(*all, "generator.output")) ? "true" : "false",
               std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  auto const schema = device->schema();
  std::println("[open] {} fw={} fpga={} hw={} api={}", schema.device_label, std::get<std::string>(*find(*all, "info.firmware")),
               std::get<std::string>(*find(*all, "info.fpga")), std::get<std::string>(*find(*all, "info.hardware")),
               std::get<std::string>(*find(*all, "info.api_version")));
  for(auto const &parameter : schema.parameters) {
    if(parameter.id == "sweep.center") {
      EXPECT_DOUBLE_EQ(parameter.ranges.at(0).min, 9e3);
      EXPECT_DOUBLE_EQ(parameter.ranges.at(0).max, 7.5e9);
    }
    if(parameter.id == "sweep.points") {
      EXPECT_GE(parameter.ranges.at(0).min, 801.0);
      std::println("[open] points {}..{}", parameter.ranges.at(0).min, parameter.ranges.at(0).max);
    }
    if(parameter.id == "rbw" || parameter.id == "sweep.span") {
      std::println("[open] {} {}..{}", parameter.id, parameter.ranges.at(0).min, parameter.ranges.at(0).max);
    }
  }
  std::println("[open] sweep.center {:g}, span {:g}, rbw {:g}, points {}, reference {:g}", real_of(*all, "sweep.center"), real_of(*all, "sweep.span"),
               real_of(*all, "rbw"), std::get<std::int64_t>(*find(*all, "sweep.points")), real_of(*all, "ref_level"));
}

TEST_F(RsaHardware, ARsaReadsBackTheSettingsAndRecordsTheCoercions) {
  open();
  auto const check_one = [&](Id const &id, Value value) {
    auto const report = device->write({{id, value}}, sink);
    ASSERT_TRUE(report.has_value()) << id << ": " << report.error().message;
    auto const &result = report->results.at(0);
    ASSERT_NE(result.outcome, Outcome::rejected) << id << ": " << result.message;
    auto const read = device->read(std::vector<Id>{id}, sink);
    ASSERT_TRUE(read.has_value());
    auto const &back = read->at(0).second;
    if(std::holds_alternative<double>(back)) {
      EXPECT_DOUBLE_EQ(std::get<double>(back), std::get<double>(result.value)) << id;
    } else {
      EXPECT_EQ(back.index(), result.value.index()) << id;
    }
    if(result.outcome == Outcome::coerced) {
      if(auto const *level = std::get_if<double>(&result.value); level != nullptr) {
        std::println("[coerced] {}: wrote {:.9g}, read back {:.9g}", id, std::get<double>(value), *level);
      } else {
        std::println("[coerced] {}", id);
      }
    }
  };
  check_one("sweep.center", Value{1.0e9});
  check_one("sweep.span", Value{1e9});
  for(std::int64_t points : {801, 4001, 64001}) {
    check_one("sweep.points", Value{points});
  }
  for(double rbw : {10.0, 3e3, 1e6, 10e6}) {
    check_one("rbw", Value{rbw});
  }
  for(char const *window : {"kaiser", "mil_6db", "blackman_harris", "rectangle", "flat_top", "hann"}) {
    check_one("window", Value{std::string{window}});
  }
  check_one("ref_level", Value{-20.0});
  check_one("attenuation.auto", Value{false});
  check_one("attenuation", Value{10.0});
  check_one("preamp", Value{true});
  check_one("preamp", Value{false});
  for(char const *detector : {"peak", "neg_peak", "rms", "sample"}) {
    check_one("detector", Value{std::string{detector}});
  }

  // which of span and edges the library adjusts, and whether the grid is inclusive
  for(auto const &[center, span, points] :
      {std::tuple{1.0e9, 1e9, std::int64_t{801}}, std::tuple{1.0e9, 123456789.0, std::int64_t{4001}}, std::tuple{2.5e9, 1e6, std::int64_t{64001}}}) {
    // the RBW goes first: a span below the RBW is refused (1103)
    ASSERT_TRUE(
        write_ok(
            {{Id{"rbw"}, Value{10e3}}, {Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{span}}, {Id{"sweep.points"}, Value{points}}})
            .has_value());
    v::Spectrum_Settings device_settings{};
    ASSERT_EQ(api.SPECTRUM_GetSettings(&device_settings), v::noError);
    std::println("[grid] center {:.1f} span {:.1f} points {}: span {:.3f} start {:.3f} stop {:.3f} (center-span/2 {:.3f}, center+span/2 {:.3f}) step "
                 "{:.6f}, step*(points-1) {:.3f} vs stop-start {:.3f} => {}",
                 center, span, points, device_settings.span, device_settings.actualStartFreq, device_settings.actualStopFreq, center - (span / 2),
                 center + (span / 2), device_settings.actualFreqStepSize, device_settings.actualFreqStepSize * static_cast<double>(points - 1),
                 device_settings.actualStopFreq - device_settings.actualStartFreq,
                 std::abs((device_settings.actualFreqStepSize * static_cast<double>(points - 1)) -
                          (device_settings.actualStopFreq - device_settings.actualStartFreq)) < 1e-6 * span
                     ? "inclusive"
                     : "not inclusive");
    EXPECT_NEAR(device_settings.actualStartFreq, center - (span / 2), span * 0.05);
    EXPECT_NEAR(device_settings.actualStopFreq, center + (span / 2), span * 0.05);
  }

  auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                {Id{"sweep.span"}, Value{100e6}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"ref_level"}, Value{-30.0}}});
  ASSERT_TRUE(report.has_value());
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const read = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "sweep.points"}, sink);
  ASSERT_TRUE(read.has_value());
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_DOUBLE_EQ(grid.start, real_of(*read, "sweep.start"));
  EXPECT_DOUBLE_EQ(grid.stop, real_of(*read, "sweep.stop"));
  EXPECT_EQ(grid.count, static_cast<std::uint32_t>(std::get<std::int64_t>(*find(*read, "sweep.points"))));
}

TEST_F(RsaHardware, ARsaCloseDuringAnAcquisitionReturnsWithin200Ms) {
  open();
  ASSERT_TRUE(
      write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  guard().note("-- watch");
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.progress_count >= 1; }, 20s)) << "no report from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close] returned after {} ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  auto const index = [&](std::string const &entry) {
    auto const watch = std::ranges::find(log, std::string{"-- watch"});
    auto const found = std::ranges::find(watch, log.end(), entry);
    return found - log.begin();
  };
  // The close stops the plugin's own acquisition and disconnects; it switches no output off.
  auto const stop = index("DEVICE_Stop");
  auto const disconnect = index("DEVICE_Disconnect");
  EXPECT_LT(stop, disconnect);
  EXPECT_LT(disconnect, static_cast<std::ptrdiff_t>(log.size()));
  for(auto const &entry : log | std::views::drop(static_cast<std::size_t>(stop))) {
    EXPECT_FALSE(entry.starts_with("TRKGEN_")) << "the close switched the generator: " << entry;
  }
  open();
}

TEST_F(RsaHardware, ARsaWriteDuringAnAcquisitionAbortsItAndTheNextFrameCarriesTheNewSettings) {
  open();
  ASSERT_TRUE(
      write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  sink.pause_after_reports(1);
  ASSERT_TRUE(device->acquire(sink).has_value());
  ASSERT_GE(sink.reports(), 1U);
  auto const stops_before = guard().stop_ms.size();
  auto const start = std::chrono::steady_clock::now();
  auto const report = write_ok({{Id{"sweep.span"}, Value{1e9}}});
  auto const elapsed = std::chrono::steady_clock::now() - start;
  ASSERT_TRUE(report.has_value());
  std::println("[write during acquisition] write {} ms; DEVICE_Stop with the acquisition pending {:.1f} ms",
               static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()),
               guard().stop_ms.size() > stops_before ? guard().stop_ms.back() : -1.0);
  EXPECT_LT(elapsed, 2s);
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->settings_sequence, report->settings_sequence);
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_NEAR(grid.stop - grid.start, 1e9, 1e7);
}

TEST_F(RsaHardware, ARsaReadDuringAnAcquisitionWaitsKeepsTheFrameAndTimesTheAcquisition) {
  open();
  struct Case {
    double rbw;
    std::int64_t points;
  };
  for(Case const point_case :
      {Case{.rbw = 100e3, .points = 801}, Case{.rbw = 10.0, .points = 801}, Case{.rbw = 3e3, .points = 801}, Case{.rbw = 1e6, .points = 801},
       Case{.rbw = 10e6, .points = 801}, Case{.rbw = 100e3, .points = 4001}, Case{.rbw = 100e3, .points = 64001}}) {
    auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                  {Id{"sweep.span"}, Value{1e9}},
                                  {Id{"rbw"}, Value{point_case.rbw}},
                                  {Id{"sweep.points"}, Value{point_case.points}},
                                  {Id{"ref_level"}, Value{-30.0}}});
    ASSERT_TRUE(report.has_value());
    auto const frames_before = sink.frames().size();
    sink.pause_after_reports(sink.reports() + 1);
    auto const started = std::chrono::steady_clock::now();
    ASSERT_TRUE(device->acquire(sink).has_value());
    // does one Get block while the acquisition is pending?
    double center = 0;
    auto const get_start = std::chrono::steady_clock::now();
    ASSERT_EQ(api.CONFIG_GetCenterFreq(&center), v::noError);
    auto const get_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - get_start).count();
    sink.script({});
    auto const read_start = std::chrono::steady_clock::now();
    auto const read = device->read(std::vector<Id>{"sweep.center"}, sink);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    auto const total = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    auto const read_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - read_start).count();
    sink.pause_after_frames(frames_before + 1);
    ASSERT_TRUE(device->acquire(sink).has_value());
    auto const frames = sink.frames();
    ASSERT_GT(frames.size(), frames_before);
    EXPECT_EQ(std::get<Grid>(frames[frames_before].x.points).count, static_cast<std::uint32_t>(point_case.points));
    EXPECT_EQ(frames[frames_before].channels[0].data.index(), 0U);
    EXPECT_EQ(std::get<std::vector<float>>(frames[frames_before].channels[0].data).size(), static_cast<std::size_t>(point_case.points));
    EXPECT_LT(total, 600.0);
    std::println("[acquisition] span 1 GHz rbw {:g} points {}: duration {:.2f} s (read waited {:.2f} s); a Get while pending took {:.1f} ms{}",
                 point_case.rbw, point_case.points, total, read_s, get_ms, get_ms > 500.0 ? " (blocks)" : "");
  }
}

// 1.88 s on the bench.
TEST_F(RsaHardware, ARsaRunsTheAlignmentAndClearsAlignmentNeeded) {
  open();
  auto const start = std::chrono::steady_clock::now();
  auto const result = device->run("align", {}, sink);
  auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  std::println("[align] ALIGN_RunAlignment took {:.2f} s", seconds);
  EXPECT_LE(seconds, 10.0);
  auto const after = current_values(*device, {"status.alignment_needed"});
  auto const *const needed = find(after, "status.alignment_needed");
  ASSERT_NE(needed, nullptr);
  EXPECT_FALSE(std::get<bool>(*needed)) << "the alignment did not clear alignment_needed";
}

// With nothing at the reference input, an external write is not applied. The library may start the receiver for the GNSS source.
TEST_F(RsaHardware, ARsaReferenceSourceRoundTrips) {
  open();
  auto const gnss_installed = find(current_values(*device, {"gps.receiver"}), "gps.receiver") != nullptr;
  Values start = current_values(*device, {"clock.source"});
  ASSERT_NE(find(start, "clock.source"), nullptr);
  if(gnss_installed) {
    start.push_back(current_values(*device, {"gps.receiver"}).front());
  }
  RestoreOnExit const restore{*device, start};
  auto const source_after = [&] { return std::get<std::string>(*find(current_values(*device, {"clock.source"}), "clock.source")); };
  std::println("[reference] the source at open: {}", std::get<std::string>(*find(start, "clock.source")));

  auto report = write_ok({{Id{"clock.source"}, Value{"gnss"}}}, "gnss");
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(source_after(), "gnss");
  report = write_ok({{Id{"clock.source"}, Value{"internal"}}}, "internal");
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(source_after(), "internal");

  auto const external = device->write({{Id{"clock.source"}, Value{"external"}}}, sink);
  ASSERT_TRUE(external.has_value()) << external.error().message;
  std::println("[reference] external with nothing at the input: {}", external->results.at(0).message);
  EXPECT_NE(external->results.at(0).outcome, Outcome::applied) << "the bench has no reference at the input";
  EXPECT_EQ(source_after(), "internal");
}

TEST_F(RsaHardware, ARsaMaximumInputLevelFollowsTheAttenuationAndTheCenter) {
  open();
  // Writing the attenuation switches auto off: the restore switches auto off, writes the attenuation, then puts
  // auto back. The guards run in reverse order.
  Values const start = current_values(*device, {"attenuation", "attenuation.auto", "sweep.center", "sweep.span", "rbw"});
  ASSERT_NE(find(start, "attenuation"), nullptr);
  ASSERT_NE(find(start, "attenuation.auto"), nullptr);
  ASSERT_NE(find(start, "sweep.center"), nullptr);
  ASSERT_NE(find(start, "sweep.span"), nullptr);
  ASSERT_NE(find(start, "rbw"), nullptr);
  RestoreOnExit const restore_window{*device,
                                     {{Id{"attenuation.auto"}, *find(start, "attenuation.auto")},
                                      {Id{"sweep.center"}, *find(start, "sweep.center")},
                                      {Id{"sweep.span"}, *find(start, "sweep.span")},
                                      {Id{"rbw"}, *find(start, "rbw")}}};
  RestoreOnExit const restore_attenuation{*device, {{Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, *find(start, "attenuation")}}};
  auto const maximum = [&] {
    BenchSink quiet;
    auto const read = device->read(std::vector<Id>{"max_input_level"}, quiet);
    EXPECT_TRUE(read.has_value()) << (read.has_value() ? "" : read.error().message);
    return read.has_value() ? real_of(*read, "max_input_level") : std::nan("");
  };
  // the window the rule reads is set first
  auto report = write_ok({{Id{"attenuation.auto"}, Value{false}},
                          {Id{"attenuation"}, Value{0.0}},
                          {Id{"sweep.center"}, Value{1e9}},
                          {Id{"sweep.span"}, Value{1e6}},
                          {Id{"rbw"}, Value{10e3}}},
                         "the window");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 20.0) << "0 dB attenuation and a 1 GHz center: the data sheet's +20 dBm";
  report = write_ok({{Id{"attenuation"}, Value{30.0}}}, "attenuation 30 dB");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more of attenuation and a center of 10 MHz or more: +33 dBm";
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr) << "the write reports the new value";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 33.0);
  report = write_ok({{Id{"attenuation"}, Value{20.0}}}, "attenuation at the 20 dB boundary");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more: the boundary itself reads 33";
  report = write_ok({{Id{"sweep.center"}, Value{10e6}}}, "center at the 10 MHz boundary");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "a center of 10 MHz or more: the boundary itself reads 33";
  report = write_ok({{Id{"sweep.center"}, Value{5e6}}}, "center 5 MHz");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 13.0) << "below 10 MHz the lowest rating applies, whatever the attenuation";
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 13.0);
  report = write_ok({{Id{"attenuation"}, Value{0.0}}}, "attenuation 0 dB below 10 MHz");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 13.0) << "the lowest rating that applies, whatever the attenuation";
  report = write_ok({{Id{"sweep.center"}, Value{1e9}}}, "center 1 GHz again");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 20.0);
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 20.0);
}

TEST_F(RsaHardware, ARsaModeSwitchesBetweenTheSpectrumAndTheIqStream) {
  open();
  auto report = write_ok({{Id{"sweep.center"}, Value{1e9}}, {Id{"sweep.span"}, Value{10e6}}}, "analyzer");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  EXPECT_EQ(spectrum->stream, "spectrum");
  report = write_ok({{Id{"mode"}, Value{std::string{"iq"}}}}, "iq");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  auto const first_rx = next_frame(report->settings_sequence);
  ASSERT_TRUE(first_rx.has_value());
  EXPECT_EQ(first_rx->stream, "rx");
  report = write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "back");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  auto const again = next_frame(report->settings_sequence);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->stream, "spectrum");
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"sweep.span"}), "sweep.span"), 10e6);
}

// Shapes only: no setup names what is on the input.
TEST_F(RsaHardware, ARsaDpxDeliversTheThreeStreamsAtEveryBitmapSize) {
  open();
  auto report =
      write_ok({{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"sweep.center"}, Value{1e9}}, {Id{"dpx.spectrogram"}, Value{true}}}, "dpx mode");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  for(std::int64_t const width : {201, 401, 801, 1001, 3001, 5001}) {
    for(std::int64_t const per_pixel : {1, 3, 5}) {
      report = write_ok({{Id{"sweep.points"}, Value{width}}, {Id{"dpx.points_per_pixel"}, Value{per_pixel}}}, "size");
      ASSERT_TRUE(report.has_value());
      auto const set = dpx_set(*device, sink, report->settings_sequence);
      ASSERT_EQ(set.size(), 3U) << width << " x " << per_pixel;
      auto const points = static_cast<std::size_t>(width * per_pixel);
      EXPECT_EQ(std::get<std::vector<float>>(set[0].channels.at(0).data).size(), points) << width << " x " << per_pixel;
      EXPECT_EQ(std::get<std::vector<float>>(set[1].channels.at(0).data).size(), static_cast<std::size_t>(width) * 201);
      auto const &times = std::get<std::vector<double>>(set[2].y.value().points);
      auto const columns = std::get<Grid>(set[2].x.points).count;
      EXPECT_EQ(std::get<std::vector<float>>(set[2].channels.at(0).data).size(), times.size() * columns);
      std::println("[dpx] width {} x {}: spectrogram {} columns, {} lines, newest to oldest {:.3f} s, gap {} overload {}", width, per_pixel, columns,
                   times.size(), times.empty() ? 0.0 : times.back(), set[0].gap, set[0].overload);
    }
  }
  report = write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "back");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  EXPECT_EQ(spectrum->stream, "spectrum");
}

TEST_F(RsaHardwareLong, ARsaIqStreamSustainsEveryRateWithoutADroppedBlock) {
  open();
  EXPECT_TRUE(write_ok({{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.center"}, Value{1e9}}, {Id{"trigger.mode"}, Value{"auto"}}}).has_value());
  struct Row {
    double rate;
    CountSink own;
    CountSink through;
  };
  std::vector<Row> rows;
  for(int step = 0; step < 13; ++step) {
    double const rate = 56e6 / static_cast<double>(1U << static_cast<unsigned>(step));
    auto const report = write_ok({{Id{"iq.sample_rate"}, Value{rate}}}, "rate");
    ASSERT_TRUE(report.has_value());
    EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"iq.sample_rate"}), "iq.sample_rate"), rate);
    // the plugin's own consumer
    CountSink own{3s};
    ASSERT_TRUE(device->acquire(own).has_value());
    rows.push_back(Row{.rate = rate, .own = own, .through = CountSink{0ms}});
  }
  // through a DeviceRunner
  IqRecorder recorder;
  runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  runner->watch();
  for(auto &row : rows) {
    ASSERT_TRUE(runner_write(*runner, recorder, {{Id{"iq.sample_rate"}, Value{row.rate}}}).has_value());
    auto const before = recorder.snapshot();
    std::this_thread::sleep_for(3s);
    auto const after = recorder.snapshot();
    row.through = after;
    row.through.samples -= before.samples;
    row.through.blocks -= before.blocks;
    row.through.gaps -= before.gaps;
    row.through.overloads -= before.overloads;
  }
  std::println("[iq rate] rate(S/s) | own: blocks samples/s gaps first-gap | runner: blocks samples/s gaps");
  for(auto const &row : rows) {
    double const through_rate = static_cast<double>(row.through.samples) / 3.0;
    std::println("[iq rate] {:.0f} | {} {:.0f} ({:.4f}) {} {} | {} {:.0f} ({:.4f}) {}", row.rate, row.own.blocks, row.own.rate(),
                 row.own.rate() / row.rate, row.own.gaps, row.own.first_block_gap, row.through.blocks, through_rate, through_rate / row.rate,
                 row.through.gaps);
    EXPECT_GT(row.own.rate(), 0.99 * row.rate) << row.rate;
    EXPECT_LE(row.own.gaps, 1U) << row.rate << ": only the first block of a run may carry a gap";
    EXPECT_GT(through_rate, 0.95 * row.rate) << row.rate;
    EXPECT_LE(row.through.gaps, 1U) << row.rate;
    EXPECT_NEAR(row.own.last_stop - row.own.first_start, static_cast<double>(row.own.samples) / row.rate,
                0.01 * static_cast<double>(row.own.samples) / row.rate)
        << row.rate << ": x follows the samples";
  }
  runner->close();
}

} // namespace
