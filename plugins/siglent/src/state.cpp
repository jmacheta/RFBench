#include "siglent_internal.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

bool is_on(std::string_view reply) { return reply == "1" || reply == "ON"; }

std::string calibration_name(std::string const &type) {
  if(type == "NONE" || type.empty()) {
    return "None";
  }
  if(type == "SOLT1") {
    return "One-port";
  }
  return type == "RESPT" ? "Through response" : type;
}

} // namespace

std::string SiglentDevice::unit() const {
  std::string const symbol = held_text(held, "unit.power");
  return symbol.empty() ? "dBm" : symbol;
}

std::vector<std::string> SiglentDevice::channels() const {
  std::vector<std::string> list;
  if(measures_network()) {
    return split(selected, '_') | std::ranges::to<std::vector<std::string>>();
  }
  for(auto const trace : iota(std::size_t{1}, max_traces + 1)) {
    auto const found = held.find(std::format("trace[{}].enabled", trace));
    if(trace == 1 || (found != held.end() && same_value(found->second, Value{true}))) {
      list.push_back(std::format("trace[{}]", trace));
    }
  }
  return list;
}

Values SiglentDevice::values() const {
  Values all = {{"mode", mode},         {"info.model", identity.model}, {"info.serial", identity.serial},        {"info.firmware", identity.firmware},
                {"options", installed}, {"continuous", continuous},     {"max_input_level", max_input_level_dbm}};
  if(measures_network()) {
    all.emplace_back("s_parameters.select", selected);
  }
  for(auto const &setting : tables.at(mode)) {
    if(available(setting) && held.contains(setting.id)) { // a refresh may have failed
      all.emplace_back(setting.id, setting.type == Type::text ? Value{calibration_name(held_text(held, setting.id))} : held.at(setting.id));
    }
  }
  return all;
}

device::scpi::Told::News SiglentDevice::take_news() {
  auto news = told.take(values(), schema());
  sequence += news.shapes_data ? 1 : 0;
  return news;
}

Result<void> SiglentDevice::read_mode() {
  auto const reply = ask("INST?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::string name = id_of({}, *reply);
  std::erase(name, '"');
  if(name != "sa" && name != "vna") {
    return fail(Code::device_error, std::format("it is in the mode '{}'; switch it to the spectrum analyzer", *reply), "mode");
  }
  std::string_view const found = name == "sa" ? analyzer_mode : network_mode;
  if(found != mode) {
    // asked first: a lost reply leaves the mode as it was, and the next look asks again
    auto const running = ask("INIT:CONT?");
    if(!running.has_value()) {
      return std::unexpected(running.error());
    }
    found_continuous = is_on(*running);
    mode = found;
    held.clear();
    put_back.clear();
    taken = false;
    if(!tables.contains(mode)) {
      tables.emplace(mode, settings_of(mode, identity.max_frequency_hz));
    }
  }
  return {};
}

/** Everything the current mode has, from the instrument. A setting stands after the one it depends on. */
Result<void> SiglentDevice::refresh() {
  auto previous = std::exchange(held, {}); // half a refresh is not kept
  for(bool const conditional : {false, true}) {
    for(auto &setting : tables.at(mode)) {
      if(setting.when.has_value() != conditional || setting.answers == false || !in_force(setting)) {
        continue;
      }
      if(auto const done = read_setting(setting); !done.has_value()) {
        held = std::move(previous);
        return done;
      }
    }
  }
  return {};
}

Result<void> SiglentDevice::read_setting(Setting &setting) {
  auto const reply = try_ask(setting.command + "?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  if(!reply->has_value()) {
    if(setting.answers == true) {
      return fail(Code::device_error, std::format("no reply to '{}?'", setting.command), setting.id);
    }
    setting.answers = false;
    host.log(Level::info, std::format("siglent: {} is left out: no reply to '{}?'", setting.id, setting.command));
    return {};
  }
  auto value = value_of(setting, **reply);
  if(!value.has_value()) {
    return std::unexpected(value.error());
  }
  setting.answers = true;
  held.insert_or_assign(setting.id, *std::move(value));
  return {};
}

} // namespace rfbench::plugins::siglent
