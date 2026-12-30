// The device on the stateful fake: the input picks the calls, what is written and which replies are lost or garbled.
#include "fake.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/fuzz_device.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

using namespace rfbench;
using namespace rfbench::device;

namespace {

constexpr auto budget = std::chrono::milliseconds(10);
constexpr std::size_t max_calls = 32;

/** The next bytes of the input; 0 once it is spent. */
class Input {
public:
  explicit Input(std::span<std::uint8_t const> data) : rest{data} {}
  [[nodiscard]] bool spent() const { return rest.empty(); }
  std::size_t below(std::size_t bound) {
    if(rest.empty() || bound == 0) {
      return 0;
    }
    auto const byte = rest.front();
    rest = rest.subspan(1);
    return byte % bound;
  }

private:
  std::span<std::uint8_t const> rest;
};

/** The fake, with the replies the input asks for lost or garbled. */
class FaultyStream final : public transport::Stream {
public:
  explicit FaultyStream(Input &input) : input{&input} {}

  transport::Result<void> write(std::string_view data) override {
    constexpr std::size_t one_in = 16;
    std::size_t const fault = opened ? input->below(one_in) : 0;
    lost = fault == 1;
    garbled = fault == 2;
    return fake.write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(lost) {
      return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the reply is lost"});
    }
    auto reply = fake.read_until(delimiter, timeout);
    if(garbled && reply.has_value()) {
      garbled = false;
      reply->erase(reply->size() / 2, reply->size() / 4);
    }
    return reply;
  }
  [[nodiscard]] std::string_view waiting() const override { return lost ? std::string_view{} : fake.waiting(); }
  void discard_input() override { fake.discard_input(); }

  bool opened = false;

private:
  tinysa_fake::FakeTinySa fake;
  Input *input;
  bool lost = false;
  bool garbled = false;
};

double number(Parameter const &parameter, Input &input) {
  if(!parameter.allowed.empty() && input.below(2) == 0) {
    return parameter.allowed[input.below(parameter.allowed.size())];
  }
  double const low = parameter.ranges.empty() ? -1.0 : parameter.ranges.front().min;
  double const high = parameter.ranges.empty() ? 1e9 : parameter.ranges.front().max;
  constexpr std::size_t steps = 8; // one step past each end too
  return low + ((high - low) * (static_cast<double>(input.below(steps + 3)) - 1.0) / static_cast<double>(steps));
}

Value value(Parameter const &parameter, Input &input) {
  switch(parameter.type) {
  case Type::boolean:
    return input.below(2) == 0;
  case Type::integer:
    return static_cast<std::int64_t>(number(parameter, input));
  case Type::choice:
    return parameter.choices.empty() ? std::string{} : parameter.choices[input.below(parameter.choices.size())].id;
  default:
    return number(parameter, input);
  }
}

void call(Device &device, Input &input) {
  test_support::FuzzSink sink{budget};
  Schema const schema = device.schema();
  switch(input.below(4)) {
  case 0:
    std::ignore = device.acquire(sink);
    break;
  case 1:
    std::ignore = device.read({}, sink);
    break;
  case 2:
    if(!schema.actions.empty()) {
      std::ignore = device.run(schema.actions[input.below(schema.actions.size())].id, {}, sink);
    }
    break;
  default: {
    Values changes;
    for(std::size_t left = 1 + input.below(3); left > 0 && !schema.parameters.empty(); --left) {
      auto const &parameter = schema.parameters[input.below(schema.parameters.size())];
      if(std::ranges::find(changes, parameter.id, &Values::value_type::first) == changes.end()) {
        changes.emplace_back(parameter.id, value(parameter, input));
      }
    }
    std::ignore = device.write(changes, sink);
  }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  Input input{{data, size}};
  test_support::QuietHost host;
  test_support::FuzzSink sink{budget};
  constexpr auto at_once = std::chrono::milliseconds(0);
  plugins::tinysa::TinySaOptions const options{
      .command_timeout = std::chrono::milliseconds(5), .drain_gap = at_once, .vbat_every = at_once, .scan_limit = at_once};
  auto stream = std::make_unique<FaultyStream>(input);
  FaultyStream *const faults = stream.get();
  auto opened = plugins::tinysa::open_tinysa(std::move(stream), host, sink, options);
  if(!opened.has_value()) {
    return 0;
  }
  faults->opened = true;
  for(std::size_t done = 0; done < max_calls && !input.spent(); ++done) {
    call(**opened, input);
  }
  return 0;
}
