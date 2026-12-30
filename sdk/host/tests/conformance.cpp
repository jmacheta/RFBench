#include <vector>

#include <gtest/gtest.h>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/host/hosted.hpp"
#include "sim_fixtures.hpp"

namespace {

using rfbench::conformance::Check;
using rfbench::conformance::Fixture;

auto hosted(std::string const &address) {
  return [address](Check, rfbench::device::Host &host, rfbench::device::Progress &progress) {
    static rfbench::host::HostedDriver driver{"sim", RFBENCH_UT_MODULE_SIM, RFBENCH_UT_HOST_PROGRAM};
    return driver.open(address, host, progress);
  };
}

std::vector<Fixture> fixtures() {
  Fixture analyzer = rfbench::plugins::sim::analyzer_fixture();
  analyzer.label = "hosted_sim_analyzer";
  analyzer.name = "sim";
  analyzer.module = RFBENCH_UT_MODULE_SIM;
  // slow enough that a cancel reaches the self test while it runs, but no random write waits for a sweep of minutes
  analyzer.open = [slow = hosted("sim:analyzer?speed=20"), fast = hosted("sim:analyzer?speed=100000")](Check check, rfbench::device::Host &host,
                                                                                                       rfbench::device::Progress &progress) {
    return check == Check::random_writes ? fast(check, host, progress) : slow(check, host, progress);
  };
  analyzer.opt_outs = {{Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"}};

  Fixture vna = rfbench::plugins::sim::vna_fixture();
  vna.label = "hosted_sim_vna";
  vna.name = "sim";
  vna.module = RFBENCH_UT_MODULE_SIM;
  vna.open = hosted("sim:vna?speed=1000");
  vna.opt_outs.push_back({Check::open_close, "", "no device sits behind the sim; open and close have nothing to change"});

  return {analyzer, vna};
}

} // namespace

RFBENCH_CONFORMANCE_SUITE(fixtures);
