#include <memory>
#include <string>
#include <vector>

#include "fake_nanovna.hpp"
#include "rfbench/conformance/suite.hpp"
#include "rfbench/plugins/nanovna/nanovna_device.hpp"

namespace {

using namespace rfbench;
using conformance::Check;
using conformance::Fixture;
using device::Value;
using plugins::nanovna::Dialect;

template <class State, class Stream> Fixture fixture_of(std::string const &label, Dialect dialect, std::string const &product) {
  auto state = std::make_shared<std::shared_ptr<State>>(std::make_shared<State>());
  Fixture fixture;
  fixture.label = label;
  fixture.name = "nanovna";
  fixture.golden = label;
  fixture.module = RFBENCH_UT_MODULE_NANOVNA;
  fixture.open = [state, dialect, product](Check /*check*/, device::Host &host, device::Progress &progress) {
    *state = std::make_shared<State>();
    return plugins::nanovna::open_nanovna(std::make_unique<Stream>(*state), {.dialect = dialect, .product = product, .max_frequency_hz = {}}, host,
                                          progress);
  };
  fixture.sent = [state] { return (*state)->sent; };
  fixture.x_units = {{"s_parameters", "Hz"}};
  fixture.safe_writes = {
      {.id = "sweep.start", .value = Value{2e6}, .out_of_range = Value{1e12}, .doc = "the window is clamped to the device's range"},
      {.id = "sweep.points",
       .value = Value{std::int64_t{55}},
       .out_of_range = Value{std::int64_t{100000}},
       .doc = "clamped to the most points the device takes"}};
  fixture.opt_outs = {{Check::stop, "cancel", "it has no action that can be cancelled"}};
  return fixture;
}

std::vector<Fixture> fixtures() {
  auto shell = fixture_of<fake_nanovna::ShellState, fake_nanovna::ShellStream>("nanovna_h4", Dialect::shell, "NanoVNA-H4");
  shell.read_only = {{"", "syncs the shell"}, {"version", "a query"}, {"sweep", "a query"},     {"bandwidth", "a query"}, {"power", "a query"},
                     {"cal", "a query"},      {"edelay", "a query"},  {"s21offset", "a query"}, {"vbat", "a query"}};
  shell.safe_writes.push_back(
      {.id = "if_bandwidth", .value = Value{4e3}, .out_of_range = Value{1e6}, .doc = "a divider of the build's highest IF bandwidth"});
  auto registers = fixture_of<fake_nanovna::RegisterState, fake_nanovna::RegisterStream>("nanovna_v2", Dialect::registers, "NanoVNA V2");
  registers.read_only = {
      {"nop", "ends a half-sent command"}, {"indicate", "a query"}, {"read f2", "a query"}, {"read f3", "a query"}, {"read f4", "a query"}};
  registers.safe_writes.push_back({.id = "average.count",
                                   .value = Value{std::int64_t{4}},
                                   .out_of_range = Value{std::int64_t{1000}},
                                   .doc = "1 to 255 measurements per frequency"});
  return {shell, registers};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
