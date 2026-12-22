// The protocol and the device calls: one command line, one reply line (a coefficient file: START, the file, END).
// Only queries, `:PORT` and nothing else are ever sent: the commands that change coefficients, the temperature target,
// the date, the factory storage or the firmware have no code here.

#include "librecal_internal.hpp"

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
constexpr auto slice = std::chrono::milliseconds(50);           // the longest wait without a stop check
constexpr auto drain_gap = std::chrono::milliseconds(300);      // a stale reply has ended after this silence
constexpr std::size_t max_ports = 4;                            // the port numbers of a through name are one digit
constexpr std::size_t max_file_size = 4U << 20U;                // bounds a reply that never ends
constexpr std::array<int, 3> oldest_firmware{0, 2, 1};          // the first with the whole-file read

std::unexpected<Error> device_error(std::string message) {
  return std::unexpected(Error{.code = Code::device_error, .message = "librecal: " + std::move(message), .id = ""});
}

template <class T> std::optional<T> number(std::string_view text) {
  T value{};
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

std::vector<std::string> split(std::string_view text, char separator) {
  std::vector<std::string> parts;
  for (auto const part : std::views::split(text, separator)) {
    parts.emplace_back(part.begin(), part.end());
  }
  return parts;
}

// The port a `port[n].standard` id names, nullopt for any other id.
std::optional<std::size_t> port_of(std::string_view id) {
  constexpr std::string_view prefix = "port[";
  constexpr std::string_view suffix = "].standard";
  if (!id.starts_with(prefix) || !id.ends_with(suffix)) {
    return std::nullopt;
  }
  return number<std::size_t>(id.substr(prefix.size(), id.size() - prefix.size() - suffix.size()));
}

// The choice id of a `:PORT?` reply: `OPEN`, `SHORT`, `LOAD`, `NONE` or `THROUGH <dest>`.
std::optional<std::string> standard_of(std::string_view reply) {
  constexpr std::string_view through = "THROUGH ";
  if (reply.starts_with(through)) {
    auto const destination = number<std::size_t>(reply.substr(through.size()));
    return destination.has_value() ? std::optional{"through" + std::to_string(*destination)} : std::nullopt;
  }
  for (auto const &[word, id] : {std::pair{"NONE", "none"}, std::pair{"OPEN", "open"}, std::pair{"SHORT", "short"},
                                 std::pair{"LOAD", "load"}}) {
    if (reply == word) {
      return id;
    }
  }
  return std::nullopt;
}

// The `:PORT <p>` argument of a choice id.
std::string argument_of(std::string_view standard) {
  constexpr std::string_view through = "through";
  if (standard.starts_with(through)) {
    return "THROUGH " + std::string{standard.substr(through.size())};
  }
  std::string word{standard};
  std::ranges::transform(word, word.begin(), [](char byte) { return static_cast<char>(byte - 'a' + 'A'); });
  return word;
}

// The file name of a table id: `coefficients.p12_through` -> `P12_THROUGH`.
std::string file_of(std::string_view id) {
  std::string name{id.substr(id.find('.') + 1)};
  std::ranges::transform(name, name.begin(), [](char byte) { return byte >= 'a' && byte <= 'z' ? static_cast<char>(byte - 'a' + 'A') : byte; });
  return name;
}

} // namespace

Result<std::string> LibreCalDevice::line(Progress &progress) {
  auto const deadline = std::chrono::steady_clock::now() + reply_timeout;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      stale = true;
      return std::unexpected(Error{.code = Code::cancelled, .message = "librecal: the call was ended before the reply", .id = ""});
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      stale = true;
      return std::unexpected(Error{.code = Code::timeout, .message = "librecal: no reply within 2 s", .id = ""});
    }
    auto got = stream->read_until(line_end, slice);
    if (got.has_value()) {
      got->resize(got->size() - line_end.size());
      return std::move(*got);
    }
    if (got.error().status != transport::Status::timeout) {
      return std::unexpected(to_device_error(got.error()));
    }
  }
}

Result<std::string> LibreCalDevice::ask(std::string_view command, Progress &progress) {
  if (stale) {
    while (stream->read_until(line_end, drain_gap).has_value()) {
    }
    stream->discard_input();
    stale = false;
  }
  if (auto const written = stream->write(std::string{command} + std::string{line_end}); !written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  return line(progress);
}

Result<std::optional<Table>> LibreCalDevice::fetch(std::string const &name, Progress &progress) {
  std::string const file = coefficient_set + " " + name;
  auto const counted = ask(":COEFF:NUM? " + file, progress);
  if (!counted.has_value()) {
    return std::unexpected(counted.error());
  }
  auto const points = number<std::size_t>(*counted);
  if (!points.has_value()) {
    return device_error("the point count of " + file + " is '" + *counted + "'");
  }
  if (*points == 0) {
    return std::nullopt; // the set has no such file
  }
  auto reply = ask(":COEFF:GET? " + file, progress);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  if (*reply != "START") {
    return device_error("the file " + file + " does not begin with START: '" + *reply + "'");
  }
  std::string text;
  for (;;) {
    reply = line(progress);
    if (!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    if (*reply == "END") {
      break;
    }
    if (*reply == "ERROR") {
      return device_error("the file " + file + " cannot be read");
    }
    text += *reply + '\n';
    if (text.size() > max_file_size) {
      stale = true;
      return device_error("the file " + file + " does not end");
    }
  }
  auto table = parse_coefficients(text, name.ends_with("_THROUGH") ? 2 : 1, *points);
  if (!table.has_value()) {
    return std::unexpected(table.error());
  }
  return std::move(*table);
}

Result<void> LibreCalDevice::refresh(Id const &id, Progress &progress) {
  auto const query = [&](std::string const &command, auto const &take) -> Result<void> {
    auto const reply = ask(command, progress);
    if (!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    if (!take(*reply)) {
      return device_error(command + " answered '" + *reply + "'");
    }
    return {};
  };
  auto const real = [](double &slot) {
    return [&slot](std::string const &reply) {
      auto const value = number<double>(reply);
      if (value.has_value()) {
        slot = *value;
      }
      return value.has_value();
    };
  };
  if (auto const port = port_of(id); port.has_value()) {
    return query(":PORT? " + std::to_string(*port), [&](std::string const &reply) {
      auto const standard = standard_of(reply);
      if (standard.has_value()) {
        standards.at(*port - 1) = *standard;
      }
      return standard.has_value();
    });
  }
  if (id == "temperature") {
    return query(":TEMP?", real(temperature_c));
  }
  if (id == "temperature.stable") {
    return query(":TEMPerature:STABLE?", [&](std::string const &reply) {
      temperature_stable = reply == "TRUE";
      return reply == "TRUE" || reply == "FALSE";
    });
  }
  if (id == "heater.power") {
    return query(":HEATer:POWer?", real(heater_w));
  }
  return {};
}

Parameter const *LibreCalDevice::parameter(Id const &id) const {
  auto const found = std::ranges::find(current_schema.parameters, id, &Parameter::id);
  return found == current_schema.parameters.end() ? nullptr : &*found;
}

Value LibreCalDevice::value_of(Id const &id) const {
  if (auto const port = port_of(id); port.has_value()) {
    return Value{standards.at(*port - 1)};
  }
  if (id == "temperature") {
    return Value{temperature_c};
  }
  if (id == "temperature.stable") {
    return Value{temperature_stable};
  }
  if (id == "heater.power") {
    return Value{heater_w};
  }
  if (id == "coefficients.set") {
    return Value{coefficient_set};
  }
  auto const table = tables.find(id);
  return table == tables.end() ? Value{} : Value{table->second};
}

Result<void> LibreCalDevice::open(Host &host, Progress &progress) {
  auto const identity = ask("*IDN?", progress);
  if (!identity.has_value()) {
    return std::unexpected(identity.error());
  }
  auto const fields = split(*identity, ',');
  if (fields.size() != 4 || fields[0] != "LibreCAL" || fields[1] != "LibreCAL") {
    return std::unexpected(Error{.code = Code::unsupported, .message = "librecal: *IDN? answered '" + *identity + "'", .id = ""});
  }
  std::array<int, 3> version{};
  auto const parts = split(fields[3], '.');
  for (auto const &[index, part] : enumerate(parts)) {
    if (index < 3) {
      version.at(static_cast<std::size_t>(index)) = number<int>(part).value_or(0);
    }
  }
  if (version < oldest_firmware) {
    return std::unexpected(
        Error{.code = Code::unsupported, .message = "librecal: firmware " + fields[3] + " is older than 0.2.1", .id = ""});
  }

  auto const counted = ask(":PORTS?", progress);
  if (!counted.has_value()) {
    return std::unexpected(counted.error());
  }
  auto const ports = number<std::size_t>(*counted);
  if (!ports.has_value() || *ports < 1 || *ports > max_ports) {
    return device_error(":PORTS? answered '" + *counted + "'");
  }

  auto const list = ask(":COEFF:LIST?", progress);
  if (!list.has_value()) {
    return std::unexpected(list.error());
  }
  auto sets = split(*list, ',');
  std::erase_if(sets, [](std::string const &name) { return name.empty() || name.contains(' '); }); // no command can name them
  if (sets.empty() || sets.front() != "FACTORY") {
    return device_error(":COEFF:LIST? answered '" + *list + "'");
  }

  coefficient_set = sets.front();
  standards.assign(*ports, "none");
  current_schema = build_schema("LibreCAL " + fields[2] + " (firmware " + fields[3] + ")", *ports, sets);
  if (auto const values = read({}, progress); !values.has_value()) {
    return std::unexpected(values.error());
  }
  host.log(Level::info, "librecal: opened " + current_schema.device_label);
  return {};
}

Result<Values> LibreCalDevice::read(std::span<Id const> ids, Progress &progress) {
  // A read of every value reports the tables read so far: all of them together take seconds.
  std::vector<Id> wanted{ids.begin(), ids.end()};
  bool const everything = wanted.empty();
  if (everything) {
    for (Parameter const &entry : current_schema.parameters) {
      wanted.push_back(entry.id);
    }
  }
  Values values;
  for (Id const &id : wanted) {
    auto const *const entry = parameter(id);
    if (entry == nullptr) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "librecal: unknown parameter " + id, .id = id});
    }
    if (entry->type == Type::table && !everything) {
      auto table = fetch(file_of(id), progress);
      if (!table.has_value()) {
        return std::unexpected(table.error());
      }
      if (table->has_value()) {
        tables.insert_or_assign(id, std::move(**table));
      } else {
        tables.erase(id);
      }
    } else if (auto const ok = refresh(id, progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    values.emplace_back(id, value_of(id));
  }
  return values;
}

Result<WriteReport> LibreCalDevice::write(Values const &changes, Progress &progress) { // NOLINT(readability-function-cognitive-complexity): one pass over the entries, then one read-back
  WriteReport report;
  report.settings_sequence = 1; // no parameter shapes data: there is none
  auto const before = standards;
  std::vector<std::size_t> sent; // the results of the ports a command was sent for
  for (auto const &[id, value] : changes) {
    auto const *const entry = parameter(id);
    auto const *const text = std::get_if<std::string>(&value);
    WriteResult result{.id = id, .outcome = Outcome::rejected, .value = {}, .message = ""};
    if (entry == nullptr) {
      result.message = "unknown parameter";
    } else if (entry->access == Access::read) {
      result.message = "read only";
    } else if (text == nullptr || !std::ranges::contains(entry->choices, *text, &Choice::id)) {
      result.message = "not one of the choices";
    } else if (auto const port = port_of(id); port.has_value()) {
      auto const reply = ask(":PORT " + std::to_string(*port) + " " + argument_of(*text), progress);
      if (!reply.has_value()) {
        return std::unexpected(reply.error());
      }
      if (reply->empty()) {
        result.outcome = Outcome::applied;
      } else {
        result.message = "the device answered '" + *reply + "'";
      }
      sent.push_back(report.results.size());
    } else { // coefficients.set, which the device does not hold
      if (*text != coefficient_set) {
        coefficient_set = *text;
        for (auto const &[table_id, table] : tables) {
          report.changed.emplace_back(table_id, Value{});
        }
        tables.clear();
      }
      result.outcome = Outcome::applied;
      report.changed.emplace_back(id, value);
    }
    if (entry != nullptr) {
      result.value = value_of(id);
    }
    report.results.push_back(std::move(result));
  }
  if (sent.empty()) {
    return report;
  }
  // A through switches two ports and a later entry may undo an earlier one: every port is read back.
  for (auto const index : iota(std::size_t{0}, standards.size())) {
    Id const id = "port[" + std::to_string(index + 1) + "].standard";
    if (auto const ok = refresh(id, progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    bool const written = std::ranges::contains(sent, id, [&](std::size_t result) { return report.results.at(result).id; });
    if (written || standards.at(index) != before.at(index)) {
      report.changed.emplace_back(id, value_of(id));
    }
  }
  for (auto const index : sent) {
    auto &result = report.results.at(index);
    Value const now = value_of(result.id);
    auto const &requested = std::ranges::find(changes, result.id, &std::pair<Id, Value>::first)->second;
    result.value = now;
    if (result.outcome == Outcome::applied && std::get<std::string>(now) != std::get<std::string>(requested)) {
      result.outcome = Outcome::coerced;
    }
  }
  return report;
}

Result<Values> LibreCalDevice::run(Id const &action, Values const & /*arguments*/, Progress & /*progress*/) {
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "librecal: unknown action " + action, .id = action});
}

// The idle read pass: the front buttons switch standards and the temperature moves. There are no frames.
Result<void> LibreCalDevice::acquire(Sink &sink) {
  Values changed;
  for (Parameter const &entry : current_schema.parameters) {
    if (sink.stop_requested() != StopReason::none) {
      break;
    }
    if (entry.type == Type::table || entry.id == "coefficients.set") {
      continue;
    }
    Value const before = value_of(entry.id);
    if (auto const ok = refresh(entry.id, sink); !ok.has_value()) {
      if (ok.error().code == Code::cancelled) {
        break;
      }
      return std::unexpected(ok.error());
    }
    Value const now = value_of(entry.id);
    bool const same = std::visit(
        [&](auto const &old) {
          if constexpr (std::equality_comparable<std::remove_cvref_t<decltype(old)>>) {
            return old == std::get<std::remove_cvref_t<decltype(old)>>(now);
          } else {
            return false; // tables are skipped above
          }
        },
        before);
    if (!same) {
      changed.emplace_back(entry.id, now);
    }
  }
  if (!changed.empty()) {
    sink.changed(std::move(changed), 1);
  }
  return {};
}

} // namespace rfbench::plugins::librecal
