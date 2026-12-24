// The simulated cable: one signal of the process, sent by a sim:analyzer in generator mode and received by one opened
// with cable=1.

#include <algorithm>
#include <cmath>
#include <mutex>

#include "sim_internal.hpp"

namespace rfbench::plugins::sim {
namespace {

struct Cable {
  std::mutex mutex;
  CableSignal signal;
};

Cable &cable() {
  static Cable one;
  return one;
}

} // namespace

CableSignal cable_signal() {
  std::scoped_lock const lock{cable().mutex};
  return cable().signal;
}

void set_cable_signal(CableSignal const &signal) {
  std::scoped_lock const lock{cable().mutex};
  cable().signal = signal;
}

double cabled_dbfs(CableSignal const &signal, double lna_db, double pga_db, bool second_antenna) {
  constexpr double cable_db = 20;
  constexpr double response_db = 10; // of the receiver at 100 MHz
  constexpr double response_hz = 1e8;
  constexpr double lna_real = 1.2;    // dB per nominal dB
  constexpr double reference_db = 22; // of both at 10 dB
  constexpr double second_antenna_db = -6;
  constexpr double compressed_dbm = -12; // the generator gives no more
  constexpr double leak_hz = 5e6;        // here a fixed leak covers the generator, whatever its level
  constexpr double leak_dbm = -30;
  double const sent = signal.hz == leak_hz ? leak_dbm : std::min(signal.dbm, compressed_dbm);
  return sent - cable_db + response_db - (10 * std::log10(signal.hz / response_hz)) + (lna_real * lna_db) + pga_db - reference_db +
         (second_antenna ? second_antenna_db : 0);
}

device::WriteResult SimDevice::write_cable_gain(device::Id const &id, double wanted) {
  constexpr double lna_step = 10;
  constexpr double pga_step = 5;
  constexpr double lna_most = 30;
  constexpr double pga_most = 10;
  auto const stepped = [](double gain, double step, double most) { return std::clamp(std::round(gain / step) * step, 0.0, most); };
  if(id == "gain.lna") {
    lna_db = stepped(wanted, lna_step, lna_most);
  } else if(id == "gain.pga") {
    pga_db = stepped(wanted, pga_step, pga_most);
  } else { // the whole gain is split over both
    lna_db = stepped(wanted / 2, lna_step, lna_most);
    pga_db = stepped(wanted - lna_db, pga_step, pga_most);
  }
  auto const held = std::get<double>(cable_value(id).value_or(device::Value{wanted}));
  auto const outcome = held == wanted ? device::Outcome::applied : device::Outcome::coerced;
  return device::WriteResult{.id = id, .outcome = outcome, .value = device::Value{held}, .message = ""};
}

std::optional<device::Value> SimDevice::cable_value(device::Id const &id) const {
  if(id == "antenna") {
    return device::Value{antenna};
  }
  if(id == "gain") {
    return device::Value{lna_db + pga_db};
  }
  if(id == "gain.lna") {
    return device::Value{lna_db};
  }
  if(id == "gain.pga") {
    return device::Value{pga_db};
  }
  return std::nullopt;
}

std::pair<double, double> SimDevice::hear_cable(device::Frame &frame) {
  CableSignal const heard = cable_signal();
  for(auto const &id : {"antenna", "gain", "gain.lna", "gain.pga"}) {
    frame.provenance.insert(frame.provenance.end(), {device::Id{id}, cable_value(id).value_or(device::Value{})});
  }
  if(!heard.on) {
    return {heard.hz, 0.0};
  }
  double const amplitude = std::pow(10.0, cabled_dbfs(heard, lna_db, pga_db, antenna == "b") / 20.0);
  frame.overload = amplitude > 1;
  return {heard.hz, std::min(amplitude, 1.0)};
}

SimDevice::~SimDevice() {
  if(drives_cable) {
    set_cable_signal({});
  }
}

} // namespace rfbench::plugins::sim
