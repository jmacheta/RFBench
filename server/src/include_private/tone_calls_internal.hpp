#ifndef RFBENCH_SERVER_TONE_CALLS_INTERNAL_HPP
#define RFBENCH_SERVER_TONE_CALLS_INTERNAL_HPP

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "level_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

// The parameters by their tags, and the mode choice that brings them.
struct Generator {
  device::Parameter frequency;
  device::Parameter level;
  std::string output;

  static std::optional<Generator> of(device::Schema const &schema) {
    auto const *const frequency = device::find_tagged(schema.parameters, "generator.frequency");
    auto const *const level = device::find_tagged(schema.parameters, "generator.level");
    auto const *const output = device::find_tagged(schema.parameters, "generator.output");
    if(frequency == nullptr || level == nullptr || output == nullptr) {
      return std::nullopt;
    }
    return Generator{.frequency = *frequency, .level = *level, .output = output->id};
  }

  // The device.mode parameter that has a generator choice, or null.
  static device::Parameter const *mode_of(device::Schema const &schema) {
    auto const *const mode = device::find_tagged(schema.parameters, "device.mode");
    bool const offers = mode != nullptr && std::ranges::contains(mode->choices, std::string{"generator"}, &device::Choice::id);
    return offers ? mode : nullptr;
  }
};

inline std::pair<double, double> limits_of(device::Parameter const &parameter, double low, double high) RFBENCH_PRE(low <= high) {
  if(parameter.ranges.empty()) {
    return {low, high};
  }
  return {std::ranges::min(parameter.ranges, {}, &device::Range::min).min, std::ranges::max(parameter.ranges, {}, &device::Range::max).max};
}

// A generator's tone and a receiver that reads its level. Both get their settings back, the generator ends switched off.
class DeviceManager::Impl::ToneCalls {
public:
  using Entry = JobCalls::Entry;

  struct Reading {
    double raw_peak = 0; // dBFS
    double floor = 0;
    bool clipped = false;
    double level = 0;      // the peak with the receiver's level calibration
    std::string unit = ""; // of the level
  };

  // `generator` null: the operator sets it
  ToneCalls(DeviceManager::Impl &manager, std::shared_ptr<Job> run, Entry sdr, Entry generator, LevelReceiver receiver,
            std::chrono::milliseconds settle)
      : calls(manager, std::move(run)), sdr(std::move(sdr)), generator(std::move(generator)), receiver(std::move(receiver)), settle(settle) {
    RFBENCH_ASSERT(this->sdr != nullptr);
  }

  Result<double> read_number(Entry const &entry, std::string const &id);
  Result<double> read_rate(); // above 0
  Result<void> prepare_generator();
  Result<void> prepare_receiver(std::optional<double> gain = std::nullopt);
  Result<void> tune(double freq_hz);
  Result<Reading> reading(double freq_hz);
  // Returns what could not be restored.
  [[nodiscard]] std::string restore();

  JobCalls calls;
  Entry const sdr;
  Entry const generator;
  LevelReceiver const receiver;
  Generator source; // without an output until the generator is prepared
  LevelInput input; // of the receiver, once prepared

private:
  Result<void> sleep(std::chrono::milliseconds duration);
  Result<Reading> sweep_reading(double freq_hz);
  Result<Reading> iq_reading(double freq_hz);

  std::chrono::milliseconds const settle;
  Values sdr_before;
  Values generator_before;
  std::optional<std::pair<std::string, Value>> mode_before;
  bool generator_touched = false;
  std::optional<double> rate; // read by tune()
};

} // namespace rfbench::server

#endif
