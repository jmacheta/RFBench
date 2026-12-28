#ifndef RFBENCH_DEVICE_SCPI_INSTRUMENT_HPP
#define RFBENCH_DEVICE_SCPI_INSTRUMENT_HPP

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/stream.hpp"

// What plugins of SCPI instruments on the network share: a table of settings that are one command each, and their addresses.

namespace rfbench::device::scpi {

/** One option of a choice setting. */
struct Token {
  std::string_view scpi; // the short form
  std::string_view id;
  std::string_view label;
  std::string_view tag_value;
};

enum class Form : std::uint8_t { number, integer, flag, choice, text };

/** Another setting that must hold a value for this one to exist. */
struct When {
  Id id;
  std::string value; // a choice id, "true" or "false"
};

/** One setting that is one SCPI command. */
struct Setting {
  Id id = {};
  std::string command = {};
  std::string label = {};
  Form form = Form::number;
  std::string unit = {};
  std::string tag = {};
  std::string group = {};
  bool shapes = false;
  std::span<Token const> tokens = {};
  std::optional<Range> range = {};
  std::vector<double> allowed = {};
  Id auto_of = {};
  std::optional<When> when = {};
  bool advanced = false;
  bool read_only = false;
  bool from_bottom = false;         // the instrument holds the level at the bottom of its grid
  std::optional<bool> answers = {}; // unset until the instrument was asked once
};

/**
 * The value a reply holds.
 *
 * @param setting the setting that was asked
 * @param reply the reply; the short and the long form of a choice are the same, and one the table does not have becomes its lowercase reply
 *
 * @return the value, or Code::device_error naming the reply
 */
[[nodiscard]] Result<Value> value_of(Setting const &setting, std::string_view reply);

/**
 * The argument that sets a value.
 *
 * @param setting the setting to write
 * @param value a value of its form; a number is clamped to the range
 *
 * @return the argument of the command
 */
[[nodiscard]] std::string argument_of(Setting const &setting, Value const &value);

/**
 * The parameter of a setting.
 *
 * @param setting the setting
 * @param unit its unit now
 * @param held the choice it holds; one the table does not have is added
 *
 * @return the parameter
 */
[[nodiscard]] Parameter parameter_of(Setting const &setting, std::string unit, std::string_view held);

/** The choice id of a reply, lowercase when the table does not have it. */
[[nodiscard]] std::string id_of(std::span<Token const> tokens, std::string_view reply);
/** The other way round, uppercase when the table does not have it. */
[[nodiscard]] std::string scpi_of(std::span<Token const> tokens, std::string_view id);

[[nodiscard]] std::string_view trim(std::string_view text);
/** The trimmed parts; an empty text has none. */
[[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator);
/** The whole text as a finite number, a leading `+` allowed. */
[[nodiscard]] std::optional<double> parse_number(std::string_view text);
[[nodiscard]] std::string text_of(double number);

/** Where an instrument listens. */
struct Endpoint {
  std::string host;
  std::uint16_t port = 5025;
};

/**
 * Splits the locator of an address.
 *
 * @param locator `<host>[:<port>]`
 *
 * @return the host and port (default 5025), or Code::invalid_argument naming the faulty part
 */
[[nodiscard]] Result<Endpoint> parse_endpoint(std::string_view locator);

/** What `*IDN?` says of an instrument a plugin drives. */
struct Named {
  std::string label;
  std::string serial;
};

/**
 * Asks the configured addresses of one plugin for `*IDN?`; an open one is listed without asking.
 *
 * @param context the running discovery
 * @param plugin the plugin's name
 * @param identify the instrument of a reply, nothing when the plugin does not drive it
 * @param label of an instrument that is not asked
 *
 * @return the instruments that answered
 */
[[nodiscard]] std::vector<Found> discover_endpoints(DiscoveryContext const &context, std::string_view plugin,
                                                    std::function<std::optional<Named>(std::string_view reply)> const &identify,
                                                    std::string_view label);

/**
 * Connects to `<plugin>:<host>[:<port>][?record=<file>]`.
 *
 * @param address the address
 * @param plugin the plugin's name
 * @param host names the directory of a recording without a file
 *
 * @return the stream, or why there is none
 */
[[nodiscard]] Result<std::unique_ptr<transport::Stream>> connect_endpoint(std::string_view address, std::string_view plugin, Host &host);

} // namespace rfbench::device::scpi

#endif
