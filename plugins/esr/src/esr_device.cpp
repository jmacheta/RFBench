#include "esr_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <set>
#include <span>
#include <tuple>

#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr auto connect_time = std::chrono::milliseconds(3000);
constexpr auto identity_time = std::chrono::milliseconds(2000);
constexpr std::array<std::pair<std::string_view, double>, 5> models{
    {{"ESR3", 3.6e9}, {"ESR7", 7e9}, {"ESR26", 26.5e9}, {"ESRP3", 3.6e9}, {"ESRP7", 7e9}}};

transport::ScpiDialect dialect_of(EsrOptions const &options) {
  transport::ScpiDialect dialect;
  dialect.timeout = options.reply_limit;
  return dialect;
}

std::string key_of(EsrLocator const &locator) {
  std::string key = std::format("{}:{}", locator.host, locator.port);
  std::ranges::transform(key, key.begin(), [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
  return key;
}

std::optional<EsrLocator> locator_of(std::string_view address) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value() || parsed->plugin != "esr") {
    return std::nullopt;
  }
  auto locator = parse_esr_locator(parsed->locator);
  return locator.has_value() ? std::optional{*std::move(locator)} : std::nullopt;
}

} // namespace

Result<EsrLocator> parse_esr_locator(std::string_view locator) {
  EsrLocator result;
  auto const colon = locator.find(':');
  result.host = locator.substr(0, colon);
  if(result.host.empty()) {
    return fail(Code::invalid_argument, "the address has no host");
  }
  if(colon != std::string_view::npos) {
    auto const text = locator.substr(colon + 1);
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), result.port);
    if(error != std::errc{} || end != text.data() + text.size() || result.port == 0) {
      return fail(Code::invalid_argument, std::format("'{}' is no port", text));
    }
  }
  return result;
}

Result<EsrIdentity> parse_esr_identity(std::string_view reply) {
  constexpr std::size_t fields = 4;
  auto const parts = split(reply, ',');
  if(parts.size() == fields && parts[0] == "Rohde&Schwarz") {
    std::string model{parts[1]};
    std::erase(model, '-'); // both ESR7 and ESR-7
    auto const known = std::ranges::find(std::span{models}, model, &std::pair<std::string_view, double>::first);
    if(known != std::span{models}.end()) {
      return EsrIdentity{
          .model = std::move(model), .serial = std::string{parts[2]}, .firmware = std::string{parts[3]}, .max_frequency_hz = known->second};
    }
  }
  return fail(Code::unsupported, std::format("this is no R&S ESR or ESRP: it answers '{}' to *IDN?", reply));
}

EsrDevice::EsrDevice(std::unique_ptr<transport::Stream> stream, Host &host, EsrOptions options)
    : stream{stream.get()}, host{host}, options{options}, scpi{std::move(stream), dialect_of(options), [this] {
                                                                 auto const stop = current == nullptr ? StopReason::none : current->stop_requested();
                                                                 return stop == StopReason::close;
                                                               }} {}

EsrDevice::~EsrDevice() {
  if(!mode.empty()) {
    release();
  }
}

Result<void> EsrDevice::open(Progress &progress) {
  Current const running{*this, progress};
  auto const reply = ask("*IDN?");
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto found = parse_esr_identity(*reply);
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  identity = *std::move(found);
  auto options_reply = ask("*OPT?");
  if(!options_reply.has_value()) {
    return std::unexpected(options_reply.error());
  }
  installed = *std::move(options_reply);
  std::ignore = scpi.write("*CLS"); // errors from before would fail the first command
  if(auto const done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
    return done;
  }
  last_look = std::chrono::steady_clock::now();
  std::ignore = take_news();
  sequence = 1;
  return {};
}

Result<std::unique_ptr<Device>> open_esr(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, EsrOptions options) {
  if(host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto opened = std::make_unique<EsrDevice>(std::move(stream), host, options);
  if(auto const done = opened->open(progress); !done.has_value()) {
    return std::unexpected(done.error());
  }
  return opened;
}

std::string_view EsrDriver::name() const { return "esr"; }

std::vector<Found> EsrDriver::discover(DiscoveryContext const &context) {
  auto const left = [&context] { return std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now()); };
  std::set<std::string> open;
  for(auto const &address : context.open) {
    if(auto const locator = locator_of(address); locator.has_value()) {
      open.insert(key_of(*locator));
    }
  }
  std::set<std::string> seen;
  std::vector<Found> found;
  for(auto const &address : context.configured) {
    auto const locator = locator_of(address);
    if(!locator.has_value() || !seen.insert(key_of(*locator)).second) {
      continue;
    }
    if(open.contains(key_of(*locator))) {
      found.push_back(Found{.address = address, .label = "R&S ESR", .serial = "", .in_use = true});
      continue;
    }
    if(left().count() <= 0) {
      continue;
    }
    auto socket = transport::TcpSocket::connect(locator->host, locator->port, std::min(connect_time, left()));
    if(!socket.has_value() || !socket->write("*IDN?\n").has_value()) {
      continue;
    }
    auto const reply = socket->read_until("\n", std::clamp(left(), std::chrono::milliseconds{0}, identity_time));
    auto const identity = reply.has_value() ? parse_esr_identity(trim(*reply)) : fail(Code::timeout, "");
    if(identity.has_value()) {
      found.push_back(Found{.address = address, .label = "R&S " + identity->model, .serial = identity->serial, .in_use = false});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> EsrDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(parsed->plugin != "esr") {
    return fail(Code::invalid_argument, std::format("'{}' is no esr address", address));
  }
  std::optional<std::filesystem::path> record;
  for(auto const &[key, value] : parsed->options) {
    if(key != "record") {
      return fail(Code::invalid_argument, "unknown option " + key);
    }
    record = value.empty() ? host.data_directory() / "session.jsonl" : std::filesystem::path{value};
  }
  auto const locator = parse_esr_locator(parsed->locator);
  if(!locator.has_value()) {
    return std::unexpected(locator.error());
  }
  auto socket = transport::TcpSocket::connect(locator->host, locator->port, connect_time);
  if(!socket.has_value()) {
    return std::unexpected(to_device_error(socket.error()));
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(*std::move(socket));
  if(record.has_value()) {
    auto recorded = transport::record(std::move(stream), *record);
    if(!recorded.has_value()) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = *std::move(recorded);
  }
  return open_esr(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::esr
