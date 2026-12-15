// The entry of every check: the opt-outs, and the dispatch to the check that does the work.

#include "rfbench/conformance/suite.hpp"

#include <gtest/gtest.h>

#include "rfbench/conformance/checks.hpp"

namespace rfbench::conformance {

void run(Fixture const &fixture, Check check) {
  bool const takes_no_opt_out = check == Check::errors || check == Check::module_abi;
  for (auto const &opt_out : fixture.opt_outs) {
    if (opt_out.check != check || !opt_out.part.empty()) {
      continue;
    }
    if (takes_no_opt_out) {
      ADD_FAILURE() << "checks 7 and 8 take no opt-out, but the fixture opts out: " << opt_out.reason;
      continue;
    }
    GTEST_SKIP() << "opted out: " << opt_out.reason;
  }
  switch (check) {
  case Check::schema:
    check_schema(fixture);
    break;
  case Check::open_close:
    check_open_close(fixture);
    break;
  case Check::read:
    check_read(fixture);
    break;
  case Check::write:
    check_write(fixture);
    break;
  case Check::acquire:
    check_acquire(fixture);
    break;
  case Check::stop:
    check_stop(fixture);
    break;
  case Check::errors:
    check_errors(fixture);
    break;
  case Check::module_abi:
    check_module_abi(fixture);
    break;
  }
}

} // namespace rfbench::conformance
