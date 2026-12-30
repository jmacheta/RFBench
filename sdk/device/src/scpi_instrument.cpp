#include "rfbench/device/scpi_instrument.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <numeric>
#include <ranges>
#include <set>
#include <system_error>
#include <utility>

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::device::scpi {

namespace {

constexpr auto connect_time = std::chrono::milliseconds(3000);
constexpr auto identity_time = std::chrono::milliseconds(2000);

std::unexpected<Error> refuse(Code code, std::string message, Id id = {}) {
  return std::unexpected{Error{.code = code, .message = std::move(message), .id = std::move(id)}};
}

/** A long form is its short form and more letters. */
Token const *token_of(std::span<Token const> tokens, std::string_view reply) {
  Token const *found = nullptr;
  for(auto const &token : tokens) {
    if(!reply.starts_with(token.scpi)) {
      continue;
    }
    auto const rest = reply.substr(token.scpi.size());
    if(rest.empty()) {
      return &token;
    }
    bool const longer_word = std::ranges::all_of(rest, [](unsigned char letter) { return std::isalpha(letter) != 0; });
    if(longer_word && (found == nullptr || found->scpi.size() < token.scpi.size())) {
      found = &token;
    }
  }
  return found;
}

std::string changed_case(std::string_view text, int (*convert)(int)) {
  std::string out;
  std::ranges::transform(text, std::back_inserter(out), [convert](unsigned char letter) { return static_cast<char>(convert(letter)); });
  return out;
}

std::string key_of(Endpoint const &endpoint) { return changed_case(std::format("{}:{}", endpoint.host, endpoint.port), std::tolower); }

std::optional<Endpoint> endpoint_of(Result<Address> const &parsed, std::string_view plugin, std::uint16_t default_port) {
  if(!parsed.has_value() || parsed->plugin != plugin) {
    return std::nullopt;
  }
  auto endpoint = parse_endpoint(parsed->locator, default_port);
  return endpoint.has_value() ? std::optional{*std::move(endpoint)} : std::nullopt;
}

/** Some instruments greet first. */
std::optional<Named> ask_name(transport::Stream &stream, std::chrono::steady_clock::time_point deadline,
                              std::function<std::optional<Named>(std::string_view)> const &identify) {
  constexpr int lines = 3;
  if(!stream.write("*IDN?\n").has_value()) {
    return std::nullopt;
  }
  for([[maybe_unused]] int const line : std::views::iota(0, lines)) {
    auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    auto const reply = stream.read_until("\n", std::clamp(left, std::chrono::milliseconds{0}, identity_time));
    if(!reply.has_value()) {
      return std::nullopt;
    }
    if(auto named = identify(trim(*reply)); named.has_value()) {
      return named;
    }
  }
  return std::nullopt;
}

} // namespace

std::string id_of(std::span<Token const> tokens, std::string_view reply) {
  std::string const upper = changed_case(trim(reply), std::toupper);
  Token const *const token = token_of(tokens, upper);
  return token != nullptr ? std::string{token->id} : changed_case(upper, std::tolower);
}

std::string scpi_of(std::span<Token const> tokens, std::string_view id) {
  auto const token = std::ranges::find(tokens, id, &Token::id);
  return token != tokens.end() ? std::string{token->scpi} : changed_case(id, std::toupper);
}

Result<Value> value_of(Setting const &setting, std::string_view reply) {
  reply = trim(reply);
  auto const number = parse_number(reply);
  switch(setting.type) {
  case Type::text: {
    std::string text{reply};
    std::erase(text, '"');
    return Value{std::string{trim(text)}};
  }
  case Type::boolean:
    if(setting.words.has_value()) {
      return Value{!reply.starts_with(setting.words->second)};
    }
    if(reply == "ON" || reply == "OFF") {
      return Value{reply == "ON"};
    }
    if(number == 0.0 || number == 1.0) {
      return Value{number == 1.0};
    }
    break;
  case Type::choice:
    if(!reply.empty()) {
      return Value{id_of(setting.tokens, number.has_value() ? text_of(*number) : std::string{reply})};
    }
    break;
  case Type::integer:
    if(number.has_value() && std::abs(*number) < 1e15) { // NOLINT(readability-magic-numbers) whole numbers of a double
      return Value{static_cast<std::int64_t>(std::llround(*number))};
    }
    break;
  case Type::real:
    if(number.has_value()) {
      return Value{*number};
    }
    break;
  default:
    break;
  }
  return refuse(Code::device_error, std::format("it answers '{}' to {}?", reply, setting.command), setting.id);
}

std::string argument_of(Setting const &setting, Value const &value) {
  if(auto const *const flag = std::get_if<bool>(&value); flag != nullptr) {
    if(setting.words.has_value()) {
      return std::string{*flag ? setting.words->first : setting.words->second};
    }
    return *flag ? "ON" : "OFF";
  }
  if(auto const *const text = std::get_if<std::string>(&value); text != nullptr) {
    return scpi_of(setting.tokens, *text);
  }
  auto const held = as_number(value);
  RFBENCH_ASSERT(held.has_value());
  double number = held.value_or(0);
  if(setting.range.has_value()) {
    number = std::clamp(number, setting.range->min, setting.range->max);
  }
  return text_of(setting.type == Type::integer ? std::round(number) : number);
}

std::string text_of(double number) { return std::format("{}", number); }

Parameter parameter_of(Setting const &setting, std::string unit, std::string_view held) {
  RFBENCH_ASSERT(!setting.id.empty());
  Parameter parameter = param(setting.id, setting.label, setting.type, std::move(unit), setting.tag, setting.shapes);
  parameter.access = setting.read_only ? Access::read : Access::read_write;
  parameter.group = setting.group;
  parameter.allowed = setting.allowed;
  parameter.auto_of = setting.auto_of;
  parameter.advanced = setting.advanced;
  if(setting.range.has_value()) {
    parameter.ranges = {*setting.range};
  }
  for(auto const &token : setting.tokens) {
    parameter.choices.push_back({.id = std::string{token.id}, .label = std::string{token.label}, .tag_value = std::string{token.tag_value}});
  }
  if(setting.type == Type::choice && !std::ranges::contains(parameter.choices, held, &Choice::id)) {
    parameter.choices.push_back({.id = std::string{held}, .label = scpi_of({}, held), .tag_value = ""});
  }
  return parameter;
}

Result<Endpoint> parse_endpoint(std::string_view locator, std::uint16_t default_port) {
  Endpoint result{.host = {}, .port = default_port};
  auto const colon = locator.find(':');
  result.host = locator.substr(0, colon);
  if(result.host.empty()) {
    return refuse(Code::invalid_argument, "the address has no host");
  }
  if(colon != std::string_view::npos) {
    auto const text = locator.substr(colon + 1);
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), result.port);
    if(error != std::errc{} || end != text.data() + text.size() || result.port == 0) {
      return refuse(Code::invalid_argument, std::format("'{}' is no port", text));
    }
  }
  return result;
}

std::vector<Found> discover_endpoints(DiscoveryContext const &context, std::string_view plugin,
                                      std::function<std::optional<Named>(std::string_view reply)> const &identify, std::string_view label,
                                      std::uint16_t default_port) {
  auto const left = [&context] { return std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now()); };
  std::set<std::string> open;
  for(auto const &address : context.open) {
    if(auto const endpoint = endpoint_of(parse_address(address), plugin, default_port); endpoint.has_value()) {
      open.insert(key_of(*endpoint));
    }
  }
  std::set<std::string> seen;
  std::vector<Found> found;
  for(auto const &address : context.configured) {
    auto const endpoint = endpoint_of(parse_address(address), plugin, default_port);
    if(!endpoint.has_value() || !seen.insert(key_of(*endpoint)).second) {
      continue;
    }
    if(open.contains(key_of(*endpoint))) {
      found.push_back(Found{.address = address, .label = std::string{label}, .serial = "", .in_use = true});
      continue;
    }
    if(left().count() <= 0) {
      continue;
    }
    auto socket = transport::TcpSocket::connect(endpoint->host, endpoint->port, std::min(connect_time, left()));
    auto named = socket.has_value() ? ask_name(*socket, context.deadline, identify) : std::nullopt;
    if(named.has_value()) {
      found.push_back(Found{.address = address, .label = std::move(named->label), .serial = std::move(named->serial), .in_use = false});
    }
  }
  return found;
}

Result<std::unique_ptr<transport::Stream>> connect_endpoint(std::string_view address, std::string_view plugin, Host &host,
                                                            std::uint16_t default_port) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(parsed->plugin != plugin) {
    return refuse(Code::invalid_argument, std::format("'{}' is no {} address", address, plugin));
  }
  std::optional<std::filesystem::path> record;
  for(auto const &[key, value] : parsed->options) {
    if(key != "record") {
      return refuse(Code::invalid_argument, "unknown option " + key);
    }
    record = record_path(value, host);
  }
  auto const endpoint = parse_endpoint(parsed->locator, default_port);
  if(!endpoint.has_value()) {
    return std::unexpected(endpoint.error());
  }
  auto socket = transport::TcpSocket::connect(endpoint->host, endpoint->port, connect_time);
  if(!socket.has_value()) {
    return std::unexpected(to_device_error(socket.error()));
  }
  return recorded(std::make_unique<transport::TcpSocket>(*std::move(socket)), record);
}

std::string held_text(Held const &held, std::string_view id) {
  auto const found = held.find(id);
  auto const *const text = found == held.end() ? nullptr : std::get_if<std::string>(&found->second);
  return text == nullptr ? std::string{} : *text;
}

double held_number(Held const &held, std::string_view id, double otherwise) {
  auto const found = held.find(id);
  return found == held.end() ? otherwise : as_number(found->second).value_or(otherwise);
}

bool in_force(Held const &held, std::span<Setting const> table, Setting const &setting) {
  std::optional<When> const *when = &setting.when;
  while(when->has_value()) {
    auto const found = held.find((*when)->id);
    if(found == held.end()) {
      return false;
    }
    auto const *const flag = std::get_if<bool>(&found->second);
    if(flag != nullptr ? *flag != ((*when)->value == "true") : !same_value(found->second, Value{(*when)->value})) {
      return false;
    }
    auto const other = std::ranges::find(table, (*when)->id, &Setting::id);
    if(other == table.end()) {
      return true;
    }
    when = &other->when;
  }
  return true;
}

bool took(Value const &wanted, Value const &now) {
  constexpr double relative = 1e-6;
  auto const left = as_number(wanted);
  auto const right = as_number(now);
  return left.has_value() && right.has_value() ? std::abs(*left - *right) <= relative * std::max(std::abs(*left), std::abs(*right))
                                               : same_value(wanted, now);
}

std::vector<std::size_t> write_order(std::vector<Parameter> const &parameters, Values const &changes,
                                     int (*rank)(Parameter const *parameter, Id const &id)) {
  std::vector<std::size_t> order(changes.size());
  std::ranges::iota(order, std::size_t{0});
  std::ranges::stable_sort(order, {}, [&](std::size_t index) {
    Id const &id = changes[index].first;
    return rank(find_parameter(parameters, id), id);
  });
  return order;
}

Told::News Told::take(Values now, Schema schema_now, std::uint64_t &sequence) {
  News news;
  bool shapes = false;
  for(auto const &[id, value] : now) {
    Value const *const old_value = find_value(values, id);
    if(old_value == nullptr || !same_value(value, *old_value)) {
      Parameter const *const parameter = find_parameter(schema_now.parameters, id);
      shapes = shapes || (parameter != nullptr && parameter->shapes_data);
      news.values.emplace_back(id, value);
    }
  }
  news.schema = schema_now != schema;
  values = std::move(now);
  schema = std::move(schema_now);
  if(shapes) {
    ++sequence;
  }
  return news;
}

} // namespace rfbench::device::scpi
