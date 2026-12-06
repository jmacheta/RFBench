// rfb capture: IQ samples of one instrument into a SigMF recording, with a line of statistics per second of samples.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <csignal>
#include <cstdint>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands.hpp"
#include "rfbench/api_json.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/version.hpp"

namespace {

using namespace std::chrono_literals;
using nlohmann::ordered_json;

constexpr std::chrono::nanoseconds read_timeout = 5s;
constexpr std::size_t block_samples = 1U << 16U;

std::atomic<bool> interrupted = false; // set by SIGINT

// What the command line asks for.
struct Request {
  std::string_view address;
  std::optional<double> center_hz, rate_hz, bandwidth_hz, gain_db, seconds, samples;
  std::string output; // the recording's name without .sigmf-data or .sigmf-meta
};

/**
 * Parses the arguments of the command.
 *
 * @param args the arguments after the command name
 * @param request the request to fill
 *
 * @return an error message, or nothing
 */
[[nodiscard]] std::optional<std::string> parse(std::span<std::string_view const> args, Request &request) {
  for(std::size_t i = 0; i < args.size(); ++i) {
    std::string_view const arg = args[i];
    if(!arg.starts_with("-")) {
      if(!request.address.empty()) {
        return "unexpected argument '" + std::string{arg} + "'";
      }
      request.address = arg;
      continue;
    }
    if(i + 1 == args.size()) {
      return std::string{arg} + " needs a value";
    }
    std::string_view const value = args[++i];
    std::optional<double> *number = arg == "--center"      ? &request.center_hz
                                    : arg == "--rate"      ? &request.rate_hz
                                    : arg == "--bandwidth" ? &request.bandwidth_hz
                                    : arg == "--gain"      ? &request.gain_db
                                    : arg == "--seconds"   ? &request.seconds
                                    : arg == "--samples"   ? &request.samples
                                                           : nullptr;
    if(number != nullptr) {
      *number = parse_number(value);
      if(!number->has_value()) {
        return "'" + std::string{value} + "' is not a number";
      }
    } else if(arg == "-o" || arg == "--output") {
      request.output = value;
      for(std::string_view const suffix : {".sigmf-data", ".sigmf-meta", ".sigmf"}) {
        if(request.output.ends_with(suffix)) {
          request.output.resize(request.output.size() - suffix.size());
        }
      }
    } else {
      return "unknown option " + std::string{arg};
    }
  }
  if(request.address.empty()) {
    return "no address";
  }
  if(request.output.empty()) {
    return "no output: -o <file>";
  }
  if(request.seconds.has_value() == request.samples.has_value()) {
    return "give either --seconds or --samples";
  }
  if(request.seconds.has_value() && !(*request.seconds > 0)) {
    return "--seconds must be positive";
  }
  if(request.samples.has_value() && (*request.samples < 1 || *request.samples != std::floor(*request.samples))) {
    return "--samples must be a positive integer";
  }
  return std::nullopt;
}

/**
 * Builds the settings to request: CF32 and the groups that the command line names.
 *
 * @param request the command line
 *
 * @return the settings
 */
[[nodiscard]] RfbenchIqSettings make_request(Request const &request) {
  RfbenchIqSettings settings = rfbench::make_iq_settings();
  settings.format = RFBENCH_SAMPLES_CF32;
  settings.fields = RFBENCH_IQ_FORMAT;
  auto set = [&](std::optional<double> const &value, double &field, RfbenchIqField bit) {
    if(value.has_value()) {
      field = *value;
      settings.fields |= bit;
    }
  };
  set(request.center_hz, settings.center_hz, RFBENCH_IQ_FREQUENCY);
  set(request.rate_hz, settings.sample_rate_hz, RFBENCH_IQ_SAMPLE_RATE);
  set(request.bandwidth_hz, settings.bandwidth_hz, RFBENCH_IQ_BANDWIDTH);
  set(request.gain_db, settings.gain_db, RFBENCH_IQ_GAIN);
  return settings;
}

/**
 * Reports a failed call.
 *
 * @param what the step that failed
 * @param error the error
 *
 * @return the exit code 1
 */
int failed(std::string_view what, rfbench::Error const &error) {
  std::println(stderr, "rfb capture: {}: {} (status {})", what, error.message, static_cast<std::uint32_t>(error.status));
  return 1;
}

/**
 * Converts a power ratio to full scale into dBFS.
 *
 * @param sum the sum of the squared magnitudes
 * @param count the number of samples
 * @param full_scale the magnitude of 0 dBFS
 *
 * @return the mean power in dBFS
 */
[[nodiscard]] double dbfs(double sum, std::uint64_t count, double full_scale) {
  return 10.0 * std::log10(sum / static_cast<double>(count) / (full_scale * full_scale));
}

/**
 * Describes the recording as SigMF metadata.
 *
 * @param request the command line
 * @param identity the instrument's identity
 * @param applied the settings the samples were taken with
 * @param first the first block written
 * @param gaps the blocks after lost samples
 *
 * @return the object
 */
[[nodiscard]] ordered_json sigmf_meta(Request const &request, rfbench::Identity const &identity, RfbenchIqSettings const &applied,
                                      rfbench::IqBlock const &first, std::uint64_t gaps) {
  std::chrono::sys_time<std::chrono::nanoseconds> const start{std::chrono::nanoseconds{first.time_ns}};
  ordered_json settings;
  settings["center_hz"] = applied.center_hz;
  settings["sample_rate_hz"] = applied.sample_rate_hz;
  settings["bandwidth_hz"] = applied.bandwidth_hz;
  settings["gain_db"] = applied.gain_db;
  settings["reference_level_dbm"] = applied.reference_level_dbm;
  settings["settings_generation"] = applied.settings_generation;
  ordered_json global;
  global["core:datatype"] = "cf32_le";
  global["core:sample_rate"] = applied.sample_rate_hz;
  global["core:version"] = "1.0.0";
  global["core:recorder"] = std::format("rfb {}", rfbench::version());
  global["core:hw"] = std::format("{} {} {}", identity.vendor, identity.model, identity.serial);
  global["core:extensions"] = ordered_json::array({{{"name", "rfbench"}, {"version", "1.0.0"}, {"optional", true}}});
  global["rfbench:address"] = request.address;
  global["rfbench:applied"] = std::move(settings);
  global["rfbench:calibration"] = rfbench::name(first.calibration);
  global["rfbench:full_scale"] = first.full_scale;
  global["rfbench:level_accuracy_db"] = first.level_accuracy_db; // null when unknown
  global["rfbench:gaps"] = gaps;
  ordered_json capture;
  capture["core:sample_start"] = 0;
  capture["core:frequency"] = applied.center_hz;
  capture["core:datetime"] = std::format("{:%FT%TZ}", start);
  return {{"global", std::move(global)}, {"captures", ordered_json::array({std::move(capture)})}, {"annotations", ordered_json::array()}};
}

} // namespace

int capture_command(std::span<std::string_view const> args) {
  Request request;
  if(auto const problem = parse(args, request); problem.has_value()) {
    std::println(stderr, "rfb capture: {}", *problem);
    return 2;
  }
  auto const instrument = rfbench::Instrument::open(request.address);
  if(!instrument.has_value()) {
    return failed("open", instrument.error());
  }
  auto const identity = instrument->identity();
  if(!identity.has_value()) {
    return failed("identity", identity.error());
  }
  std::optional<rfbench::Iq> const iq = instrument->iq();
  if(!iq.has_value()) {
    std::println(stderr, "rfb capture: {} does not offer iq.v1", request.address);
    return 1;
  }
  auto const applied = iq->configure(make_request(request));
  if(!applied.has_value()) {
    return failed("configure", applied.error());
  }
  std::println("center {:.0f} Hz, sample rate {:.0f} Hz, bandwidth {:.0f} Hz, gain {:.1f} dB", applied->center_hz, applied->sample_rate_hz,
               applied->bandwidth_hz, applied->gain_db);
  auto const wanted =
      static_cast<std::uint64_t>(std::round(request.samples.has_value() ? *request.samples : *request.seconds * applied->sample_rate_hz));
  std::ofstream data{request.output + ".sigmf-data", std::ios::binary};
  if(!data.is_open()) {
    std::println(stderr, "rfb capture: cannot write {}.sigmf-data", request.output);
    return 1;
  }
  if(auto const started = iq->start(); !started.has_value()) {
    return failed("start", started.error());
  }
  std::signal(SIGINT, [](int) { interrupted = true; });
  std::vector<std::complex<float>> buffer(block_samples);
  std::optional<rfbench::IqBlock> first;
  std::uint64_t written = 0, gaps = 0, second_count = 0, second_gaps = 0;
  double second_sum = 0.0, total_sum = 0.0;
  auto const per_second = static_cast<std::uint64_t>(std::max(1.0, applied->sample_rate_hz));
  while(written < wanted && !interrupted) {
    auto const block = iq->read(read_timeout, buffer);
    if(!block.has_value()) {
      iq->stop();
      return failed("read", block.error());
    }
    if(block->settings_generation != applied->settings_generation) {
      continue; // taken before the configure
    }
    if(!first.has_value()) {
      first = *block;
    }
    std::uint64_t const count = std::min<std::uint64_t>(block->count, wanted - written);
    double sum = 0.0;
    for(std::uint64_t index = 0; index < count; ++index) {
      sum += std::norm(buffer[index]);
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): writes the samples' bytes
    data.write(reinterpret_cast<char const *>(buffer.data()), static_cast<std::streamsize>(count * sizeof(buffer[0])));
    std::uint64_t const gap = (block->flags & RFBENCH_RESULT_GAP) != 0 ? 1 : 0;
    gaps += gap;
    second_gaps += gap;
    total_sum += sum;
    second_sum += sum;
    second_count += count;
    written += count;
    if(second_count >= per_second || written == wanted) {
      std::println("{:.3f} s  {} samples  power {:.1f} dBFS  overflows {}", static_cast<double>(written) / applied->sample_rate_hz, second_count,
                   dbfs(second_sum, second_count, block->full_scale), second_gaps);
      second_count = second_gaps = 0;
      second_sum = 0.0;
    }
  }
  iq->stop();
  if(!first.has_value()) {
    std::println(stderr, "rfb capture: interrupted before the first sample");
    return 1;
  }
  if(!data.flush()) {
    std::println(stderr, "rfb capture: cannot write {}.sigmf-data", request.output);
    return 1;
  }
  std::ofstream meta{request.output + ".sigmf-meta"};
  if(!(meta << sigmf_meta(request, *identity, *applied, *first, gaps).dump(2) << '\n').flush()) {
    std::println(stderr, "rfb capture: cannot write {}.sigmf-meta", request.output);
    return 1;
  }
  std::println("{} samples, power {:.1f} dBFS, overflows {}, {} {}", written, dbfs(total_sum, written, first->full_scale), gaps,
               rfbench::name(first->calibration), request.output + ".sigmf-meta");
  return 0;
}
