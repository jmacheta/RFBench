// Helpers shared by the test programs of InstrumentControl.
#ifndef RFBENCH_TEST_CONTROL_TEST_SUPPORT_HPP
#define RFBENCH_TEST_CONTROL_TEST_SUPPORT_HPP

#include <chrono>
#include <cstddef>
#include <expected>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"

namespace control_test {

/**
 * Opens an instrument and starts its control thread. The control is shared so a hung instrument can pin itself for its abandoned
 * thread, exactly as the Engine's controls do.
 *
 * @param address the address
 * @param on_state the state listener
 * @param buffer_pool_bytes the byte budget of the instrument's BufferPool, the default for 0
 *
 * @return the instrument
 */
[[nodiscard]] inline std::shared_ptr<rfbench::InstrumentControl>
open(std::string_view address, std::move_only_function<void(rfbench::LifecycleState)> on_state = nullptr, std::size_t buffer_pool_bytes = 0) {
  auto instrument = rfbench::Instrument::open(address);
  EXPECT_TRUE(instrument.has_value());
  return std::make_shared<rfbench::InstrumentControl>(std::move(instrument).value(), std::move(on_state), nullptr, nullptr, buffer_pool_bytes);
}

/**
 * Makes a callback that fulfils a promise, and the future of it.
 *
 * @return the callback and the future
 */
template <class T> [[nodiscard]] inline std::pair<rfbench::Done<T>, std::future<std::expected<T, rfbench::Error>>> promised() {
  auto promise = std::make_shared<std::promise<std::expected<T, rfbench::Error>>>();
  auto future = promise->get_future();
  return {[promise](std::expected<T, rfbench::Error> result) { promise->set_value(std::move(result)); }, std::move(future)};
}

/**
 * Makes a sim address that carries a scenario as inline JSON.
 *
 * @param body the scenario JSON
 *
 * @return the address
 */
[[nodiscard]] inline std::string inline_address(std::string_view body) { return "sim:" + std::string{body}; }

/**
 * Waits until a condition holds.
 *
 * @param condition the condition
 * @param budget how long to wait, 5 s by default
 *
 * @return whether it held within the budget
 */
template <class Condition> [[nodiscard]] inline bool eventually(Condition condition, std::chrono::nanoseconds budget = std::chrono::seconds{5}) {
  auto const deadline = std::chrono::steady_clock::now() + budget;
  while(!condition()) {
    if(std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{1});
  }
  return true;
}

} // namespace control_test

#endif
