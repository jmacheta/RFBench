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

constexpr std::array<std::pair<std::string_view, double>, 5> models{
    {{"ESR3", 3.6e9}, {"ESR7", 7e9}, {"ESR26", 26.5e9}, {"ESRP3", 3.6e9}, {"ESRP7", 7e9}}};

transport::ScpiDialect dialect_of(EsrOptions const &options) {
  transport::ScpiDialect dialect;
  dialect.timeout = options.reply_limit;
  return dialect;
}

} // namespace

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
                                                                 return stop == StopReason::close || stop == StopReason::cancel;
                                                               }} {}

EsrDevice::~EsrDevice() {
  if(!mode.empty()) {
    release();
  }
}

Result<void> EsrDevice::open(Progress &progress) {
  ProgressScope const running{current, progress};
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
  RFBENCH_ASSERT(stream != nullptr);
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
  return discover_endpoints(
      context, "esr",
      [](std::string_view reply) -> std::optional<Named> {
        auto identity = parse_esr_identity(reply);
        return identity.has_value() ? std::optional{Named{.label = "R&S " + identity->model, .serial = std::move(identity->serial)}} : std::nullopt;
      },
      "R&S ESR");
}

Result<std::unique_ptr<Device>> EsrDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto stream = connect_endpoint(address, "esr", host);
  return stream.has_value() ? open_esr(*std::move(stream), host, progress) : std::unexpected(stream.error());
}

} // namespace rfbench::plugins::esr
