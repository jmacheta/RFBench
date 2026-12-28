#include "siglent_internal.hpp"

#include <format>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

transport::ScpiDialect dialect_of(SiglentOptions const &options) {
  transport::ScpiDialect dialect;
  dialect.error_query = "*ESR?"; // its manuals have no SYST:ERR?
  dialect.errors = transport::ScpiErrors::event_status;
  dialect.timeout = options.reply_limit;
  return dialect;
}

} // namespace

SiglentDevice::SiglentDevice(std::unique_ptr<transport::Stream> stream, Host &host, SiglentOptions options)
    : stream{stream.get()}, host{host}, options{options}, scpi{std::move(stream), dialect_of(options), [this] {
                                                                 auto const stop = current == nullptr ? StopReason::none : current->stop_requested();
                                                                 return stop == StopReason::close;
                                                               }} {}

SiglentDevice::~SiglentDevice() {
  if(!mode.empty()) {
    release();
  }
}

Result<void> SiglentDevice::open(Progress &progress) {
  Current const running{*this, progress};
  if(auto done = identify(); !done.has_value()) {
    return done;
  }
  auto const listed = try_ask("SYST:OPT?");
  if(!listed.has_value()) {
    return std::unexpected(listed.error());
  }
  installed = listed->value_or("");
  std::ignore = scpi.write("*CLS"); // errors from before would fail the first command
  if(auto done = read_mode().and_then([this] { return refresh(); }); !done.has_value()) {
    return done;
  }
  last_look = std::chrono::steady_clock::now();
  std::ignore = take_news();
  sequence = 1;
  return {};
}

Result<std::unique_ptr<Device>> open_siglent(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, SiglentOptions options) {
  if(host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto opened = std::make_unique<SiglentDevice>(std::move(stream), host, options);
  if(auto const done = opened->open(progress); !done.has_value()) {
    return std::unexpected(done.error());
  }
  return opened;
}

std::string_view SiglentDriver::name() const { return "siglent"; }

std::vector<Found> SiglentDriver::discover(DiscoveryContext const &context) {
  return discover_endpoints(
      context, "siglent",
      [](std::string_view reply) -> std::optional<Named> {
        auto identity = parse_siglent_identity(reply);
        return identity.has_value() ? std::optional{Named{.label = "Siglent " + identity->model, .serial = std::move(identity->serial)}}
                                    : std::nullopt;
      },
      "Siglent");
}

Result<std::unique_ptr<Device>> SiglentDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto stream = connect_endpoint(address, "siglent", host);
  return stream.has_value() ? open_siglent(*std::move(stream), host, progress) : std::unexpected(stream.error());
}

} // namespace rfbench::plugins::siglent
