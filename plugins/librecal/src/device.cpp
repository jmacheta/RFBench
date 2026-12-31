// Only queries and `:PORT` are ever sent: the commands that change coefficients, the temperature target, the date, the factory
// storage or the firmware have no code here.

#include "librecal_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

namespace rfbench::plugins::librecal {

using namespace rfbench::device;

namespace {

constexpr auto reply_timeout = std::chrono::milliseconds(2000); // per reply line
constexpr auto drain_gap = std::chrono::milliseconds(300);      // a stale reply has ended after this silence
constexpr auto longest_drain = std::chrono::milliseconds(10000);
constexpr std::size_t max_ports = 4;             // the port numbers of a through name are one digit
constexpr std::size_t max_file_size = 4U << 20U; // bounds a reply that never ends
constexpr unsigned char last_ascii = 0x7f;
constexpr std::size_t max_set_name = 46;               // the module builds "0:/<name>" in 50 bytes
constexpr std::array<int, 3> oldest_firmware{0, 2, 1}; // the first with the whole-file read

constexpr std::string_view all_ports = "ports.standard";

std::unexpected<Error> device_error(std::string message) {
  return std::unexpected(Error{.code = Code::device_error, .message = "librecal: " + std::move(message), .id = ""});
}

template <class T> std::optional<T> number(std::string_view text) {
  T value{};
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

std::vector<std::string> split(std::string_view text, char separator) {
  std::vector<std::string> parts;
  for(auto const part : std::views::split(text, separator)) {
    parts.emplace_back(part.begin(), part.end());
  }
  return parts;
}

std::optional<std::size_t> port_of(std::string_view id) {
  constexpr std::string_view prefix = "port[";
  constexpr std::string_view suffix = "].standard";
  if(!id.starts_with(prefix) || !id.ends_with(suffix)) {
    return std::nullopt;
  }
  return number<std::size_t>(id.substr(prefix.size(), id.size() - prefix.size() - suffix.size()));
}

// `OPEN`, `SHORT`, `LOAD`, `NONE` or `THROUGH <dest>`
std::optional<std::string> standard_of(std::string_view reply) {
  constexpr std::string_view through = "THROUGH ";
  if(reply.starts_with(through)) {
    auto const destination = number<std::size_t>(reply.substr(through.size()));
    return destination.has_value() ? std::optional{"through" + std::to_string(*destination)} : std::nullopt;
  }
  for(auto const &[word, id] : {std::pair{"NONE", "none"}, std::pair{"OPEN", "open"}, std::pair{"SHORT", "short"}, std::pair{"LOAD", "load"}}) {
    if(reply == word) {
      return id;
    }
  }
  return std::nullopt;
}

std::string upper(std::string_view text) {
  std::string word{text};
  std::ranges::transform(word, word.begin(), [](char byte) { return byte >= 'a' && byte <= 'z' ? static_cast<char>(byte - 'a' + 'A') : byte; });
  return word;
}

std::string argument_of(std::string_view standard) RFBENCH_PRE(!standard.empty()) {
  constexpr std::string_view through = "through";
  if(standard.starts_with(through)) {
    return "THROUGH " + std::string{standard.substr(through.size())};
  }
  return upper(standard);
}

// `coefficients.p12_through` -> `P12_THROUGH`
std::string file_of(std::string_view id) RFBENCH_PRE(id.starts_with("coefficients.")) { return upper(id.substr(id.find('.') + 1)); }

} // namespace

Result<std::string> LibreCalDevice::line(Progress &progress) {
  auto got = read_reply(*stream, line_end, reply_timeout, progress);
  if(!got.has_value()) {
    stale = true;
    got.error().message = "librecal: " + got.error().message;
    return got;
  }
  got->resize(got->size() - line_end.size());
  return got;
}

Result<std::string> LibreCalDevice::ask(std::string_view command, Progress &progress) {
  if(stale) {
    drain(*stream, line_end, {.quiet = drain_gap, .longest = longest_drain}, progress);
    stale = false;
  }
  if(auto const written = stream->write(std::string{command} + std::string{line_end}); !written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  return line(progress);
}

Result<std::optional<Table>> LibreCalDevice::fetch(std::string const &name, Progress &progress) {
  std::string const file = coefficient_set + " " + name;
  auto const counted = ask(":COEFF:NUM? " + file, progress);
  if(!counted.has_value()) {
    return std::unexpected(counted.error());
  }
  auto const points = number<std::size_t>(*counted);
  if(!points.has_value()) {
    return device_error("the point count of " + file + " is '" + *counted + "'");
  }
  if(*points == 0) {
    return std::nullopt; // the set has no such file
  }
  auto reply = ask(":COEFF:GET? " + file, progress);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  if(*reply != "START") {
    return device_error("the file " + file + " does not begin with START: '" + *reply + "'");
  }
  std::string text;
  for(;;) {
    reply = line(progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    // The firmware sends END straight behind the file, whatever its last byte is (FW Touchstone.cpp, PrintFile).
    if(reply->ends_with("END")) {
      std::string_view const before{reply->data(), reply->size() - 3};
      if(!before.substr(before.rfind('\n') + 1).starts_with('!')) { // a comment may end in END
        text += before;
        break;
      }
    }
    if(*reply == "ERROR") {
      return device_error("the file " + file + " cannot be read");
    }
    text += *reply + '\n';
    if(text.size() > max_file_size) {
      stale = true;
      return device_error("the file " + file + " does not end");
    }
  }
  auto table = parse_coefficients(text, name.ends_with("_THROUGH") ? 2 : 1, *points);
  if(!table.has_value()) {
    return std::unexpected(table.error());
  }
  return std::move(*table);
}

Result<void> LibreCalDevice::refresh(Id const &id, Progress &progress) {
  auto const query = [&](std::string const &command, auto const &take) -> Result<void> {
    auto const reply = ask(command, progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    if(!take(*reply)) {
      return device_error(command + " answered '" + *reply + "'");
    }
    return {};
  };
  auto const real = [](double &slot) {
    return [&slot](std::string const &reply) {
      auto const value = number<double>(reply);
      if(value.has_value()) {
        slot = *value;
      }
      return value.has_value();
    };
  };
  if(auto const port = port_of(id); port.has_value()) {
    return query(":PORT? " + std::to_string(*port), [&](std::string const &reply) {
      auto const standard = standard_of(reply);
      if(standard.has_value()) {
        standards.at(*port - 1) = *standard;
      }
      return standard.has_value();
    });
  }
  if(id == "temperature") {
    return query(":TEMP?", real(temperature_c));
  }
  if(id == "temperature.stable") {
    return query(":TEMPerature:STABLE?", [&](std::string const &reply) {
      temperature_stable = reply == "TRUE";
      return reply == "TRUE" || reply == "FALSE";
    });
  }
  if(id == "heater.power") {
    return query(":HEATer:POWer?", real(heater_w));
  }
  return {};
}

Value LibreCalDevice::value_of(Id const &id) const {
  if(id == all_ports) {
    bool const alike = std::ranges::all_of(standards, [&](std::string const &standard) { return standard == standards.front(); });
    return alike && !standards.front().starts_with("through") ? Value{standards.front()} : Value{};
  }
  if(auto const port = port_of(id); port.has_value()) {
    return Value{standards.at(*port - 1)};
  }
  if(id == "temperature") {
    return Value{temperature_c};
  }
  if(id == "temperature.stable") {
    return Value{temperature_stable};
  }
  if(id == "heater.power") {
    return Value{heater_w};
  }
  if(id == "coefficients.set") {
    return Value{coefficient_set};
  }
  auto const table = tables.find(id);
  return table == tables.end() ? Value{} : Value{table->second};
}

Result<void> LibreCalDevice::open(Host &host, Progress &progress) {
  auto const identity = ask("*IDN?", progress);
  if(!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  auto const fields = split(*identity, ',');
  if(fields.size() != 4 || fields[0] != "LibreCAL" || fields[1] != "LibreCAL") {
    return std::unexpected(Error{.code = Code::unsupported, .message = "librecal: *IDN? answered '" + *identity + "'", .id = ""});
  }
  std::array<int, 3> version{};
  auto const parts = split(fields[3], '.');
  for(auto const &[index, part] : enumerate(parts)) {
    if(index < 3) {
      // Leading digits: "1-rc1" is 1.
      std::from_chars(part.data(), part.data() + part.size(), version.at(static_cast<std::size_t>(index)));
    }
  }
  if(version < oldest_firmware) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "librecal: firmware " + fields[3] + " is older than 0.2.1", .id = ""});
  }

  auto const counted = ask(":PORTS?", progress);
  if(!counted.has_value()) {
    return std::unexpected(counted.error());
  }
  auto const ports = number<std::size_t>(*counted);
  if(!ports.has_value() || *ports < 1 || *ports > max_ports) {
    return device_error(":PORTS? answered '" + *counted + "'");
  }

  auto const list = ask(":COEFF:LIST?", progress);
  if(!list.has_value()) {
    return std::unexpected(list.error());
  }
  auto sets = split(*list, ',');
  // No command can name one with a space or no ASCII, and a longer one overruns the module's path buffer (FW Touchstone.cpp).
  std::erase_if(sets, [](std::string const &name) {
    return name.empty() || name.size() > max_set_name || name.contains(' ') ||
           std::ranges::any_of(name, [](char byte) { return static_cast<unsigned char>(byte) > last_ascii; });
  });
  if(sets.empty() || sets.front() != "FACTORY") {
    return device_error(":COEFF:LIST? answered '" + *list + "'");
  }

  coefficient_set = sets.front();
  standards.assign(*ports, "none");
  current_schema = build_schema("LibreCAL " + fields[2] + " (firmware " + fields[3] + ")", *ports, sets);
  if(auto const values = read({}, progress); !values.has_value()) {
    return std::unexpected(values.error());
  }
  host.log(Level::info, "librecal: opened " + current_schema.device_label);
  return {};
}

Result<Values> LibreCalDevice::read(std::span<Id const> ids, Progress &progress) {
  // All tables together take seconds, so each is reported as it comes.
  std::vector<Id> wanted{ids.begin(), ids.end()};
  bool const everything = wanted.empty();
  if(everything) {
    for(Parameter const &entry : current_schema.parameters) {
      wanted.push_back(entry.id);
    }
  }
  Values values;
  for(Id const &id : wanted) {
    auto const *const entry = find_parameter(current_schema.parameters, id);
    if(entry == nullptr) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "librecal: unknown parameter " + id, .id = id});
    }
    if(entry->type == Type::table && !everything) {
      auto table = fetch(file_of(id), progress);
      if(!table.has_value()) {
        return std::unexpected(table.error());
      }
      if(table->has_value()) {
        tables.insert_or_assign(id, std::move(**table));
      } else {
        tables.erase(id);
      }
    } else if(auto const ok = refresh(id, progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    values.emplace_back(id, value_of(id));
  }
  return values;
}

Result<std::string> LibreCalDevice::switch_port(std::size_t port, std::string_view standard, Progress &progress) {
  auto const reply = ask(":PORT " + std::to_string(port) + " " + argument_of(standard), progress);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  return reply->empty() ? std::string{} : "the device answered '" + *reply + "'";
}

// The tables read so far are of the other set.
void LibreCalDevice::choose_set(std::string const &wanted, Values &changed) {
  if(wanted == coefficient_set) {
    return;
  }
  coefficient_set = wanted;
  for(auto const &[table_id, table] : tables) {
    changed.emplace_back(table_id, Value{});
  }
  tables.clear();
}

Values LibreCalDevice::port_values() const {
  Values values;
  for(auto const index : iota(std::size_t{0}, standards.size())) {
    Id id = "port[" + std::to_string(index + 1) + "].standard";
    Value value = value_of(id);
    values.emplace_back(std::move(id), std::move(value));
  }
  values.emplace_back(all_ports, value_of(Id{all_ports}));
  return values;
}

Result<WriteReport> LibreCalDevice::write(Values const &changes, Progress &progress) {
  WriteReport report;
  report.settings_sequence = 1; // no parameter shapes data
  Values const before = port_values();
  std::vector<std::size_t> sent; // the results of the ports a command was sent for
  for(auto const &[id, value] : changes) {
    WriteResult result{.id = id, .outcome = Outcome::rejected, .value = {}, .message = ""};
    if(auto const reason = check_change(current_schema.parameters, id, value); reason.has_value()) {
      result.message = *reason;
    } else if(auto const port = port_of(id); port.has_value() || id == all_ports) {
      for(auto const number : iota(port.value_or(1), port.value_or(standards.size()) + 1)) {
        auto refusal = switch_port(number, std::get<std::string>(value), progress);
        if(!refusal.has_value()) {
          return std::unexpected(refusal.error());
        }
        if(!refusal->empty()) {
          result.message = std::move(*refusal);
        }
      }
      result.outcome = result.message.empty() ? Outcome::applied : Outcome::rejected;
      sent.push_back(report.results.size());
    } else { // coefficients.set, which the device does not hold
      choose_set(std::get<std::string>(value), report.changed);
      result.outcome = Outcome::applied;
      report.changed.emplace_back(id, value);
    }
    if(find_parameter(current_schema.parameters, id) != nullptr) {
      result.value = value_of(id);
    }
    report.results.push_back(std::move(result));
  }
  if(!sent.empty()) {
    if(auto const done = read_back(changes, sent, before, report, progress); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  return report;
}

// A through switches two ports and a later entry may undo an earlier one: every port is read back.
Result<void> LibreCalDevice::read_back(Values const &changes, std::span<std::size_t const> sent, Values const &before, WriteReport &report,
                                       Progress &progress) {
  for(auto const &[id, value] : before) {
    if(id != all_ports) {
      if(auto const done = refresh(id, progress); !done.has_value()) {
        return done;
      }
    }
  }
  Values now = port_values();
  for(auto const &[held, old] : std::views::zip(now, before)) {
    bool const written = std::ranges::contains(sent, held.first, [&](std::size_t result) { return report.results.at(result).id; });
    if(written || !same_value(held.second, old.second)) {
      report.changed.push_back(std::move(held));
    }
  }
  for(auto const index : sent) {
    auto &result = report.results.at(index);
    result.value = value_of(result.id);
    // The results stand in the order of the changes.
    if(result.outcome == Outcome::applied && !same_value(result.value, changes.at(index).second)) {
      result.outcome = Outcome::coerced;
    }
  }
  return {};
}

Result<Values> LibreCalDevice::run(Id const &action, Values const & /*arguments*/, Progress & /*progress*/) {
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "librecal: unknown action " + action, .id = action});
}

// The front buttons switch standards and the temperature moves. There are no frames.
Result<void> LibreCalDevice::acquire(Sink &sink) {
  std::vector<Id> polled;
  for(Parameter const &entry : current_schema.parameters) {
    if(entry.type != Type::table && entry.id != "coefficients.set" && entry.id != all_ports) {
      polled.push_back(entry.id);
    }
  }
  auto const held = [&] {
    Values values;
    for(Id const &id : polled) {
      values.emplace_back(id, value_of(id));
    }
    values.emplace_back(all_ports, value_of(Id{all_ports}));
    return values;
  };
  Values const before = held();
  Result<void> ended;
  for(Id const &id : polled) {
    if(sink.stop_requested() != StopReason::none) {
      break;
    }
    if(auto const ok = refresh(id, sink); !ok.has_value()) {
      if(ok.error().code != Code::cancelled) {
        ended = ok;
      }
      break;
    }
  }
  // What was read before a failure is told: the next poll compares with it.
  if(Values changed = changed_since(before, held()); !changed.empty()) {
    sink.changed(std::move(changed), 1);
  }
  return ended;
}

} // namespace rfbench::plugins::librecal
