#include "rfbench/server.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <nlohmann/json.hpp>
#ifdef RFBENCH_TLS
#include <boost/asio/ssl.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/ssl.h>
#endif

#include "rfbench/api_json.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/log.hpp"
#include "rfbench/markers.hpp"
#include "rfbench/measurements.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench/security.hpp"
#include "rfbench/version.hpp"

namespace rfbench {

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;
using nlohmann::ordered_json;
using namespace std::chrono_literals;

constexpr int api_major = 1;
constexpr int api_minor = 0;
constexpr std::size_t largest_request = 1U << 20U;
constexpr double default_acquire_timeout_s = 30.0;
constexpr double default_max_rate_hz = 30.0;
constexpr std::size_t default_peak_count = 10;
constexpr double default_excursion_db = 6.0;
constexpr std::size_t max_references = 32;                      // per session and instrument
constexpr std::size_t most_pending_traces = 8;                  // trace frames queued for one session; the next ones are dropped
constexpr double longest_acquire_timeout_s = 365.0 * 24 * 3600; // a longer timeout waits as long
constexpr std::chrono::seconds upgrade_timeout = 30s;           // for the TLS handshake and the HTTP request that opens the WebSocket
constexpr unsigned most_failed_hellos = 5;                      // from one address, before it waits
constexpr std::chrono::seconds hello_lockout = 60s;             // after the last failed hello, before the address may try again

using PlainWebSocket = websocket::stream<beast::tcp_stream>;
#ifdef RFBENCH_TLS
using TlsWebSocket = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;
using WebSocket = std::variant<PlainWebSocket, TlsWebSocket>;
#else
using WebSocket = std::variant<PlainWebSocket>;
#endif

// The error codes of the API, and those of the JSON-RPC layer itself.
enum class Code : std::int16_t {
  parse_error = -32700,
  invalid_request = -32600,
  method_not_found = -32601,
  invalid_argument = 1001,
  unsupported = 1002,
  timeout = 1003,
  aborted = 1004,
  disconnected = 1005,
  in_use = 1006,
  device_error = 1007,
  internal = 1008,
  wrong_mode = 1010,
  not_authenticated = 2001,
  not_permitted = 2002,
  not_controller = 2003,
  unknown_instrument = 2004,
  safety_limit = 2005,
  unsupported_api_version = 2006,
};

// A request that fails: the methods throw it and the dispatcher answers with it.
struct Failure : std::runtime_error {
  /**
   * Makes the failure.
   *
   * @param code the error code
   * @param message the text for people
   * @param data the details, null for none
   */
  Failure(Code code, std::string const &message, ordered_json data = nullptr);

  Code code;
  ordered_json data;
};

// data in braces would become an array holding data
Failure::Failure(Code code, std::string const &message, ordered_json data) : std::runtime_error{message}, code{code}, data(std::move(data)) {}

/**
 * Turns a driver's or the control thread's error into the API's.
 *
 * @param error the error
 * @param names the names of the fields bits of the capability that failed
 *
 * @return the failure, with the setting that refused in data
 */
[[nodiscard]] Failure failure_of(Error const &error, std::string_view (*names)(std::uint64_t) noexcept = setting_name) {
  static constexpr std::array<Code, 11> codes{Code::internal, Code::invalid_argument, Code::unsupported, Code::timeout,
                                              Code::aborted,  Code::disconnected,     Code::in_use,      Code::device_error,
                                              Code::internal, Code::internal,         Code::wrong_mode};
  Code const code = error.status == safety_limit_status ? Code::safety_limit : error.status < codes.size() ? codes[error.status] : Code::internal;
  std::string_view const setting = names(error.field);
  return {code, error.message, setting.empty() ? ordered_json(nullptr) : ordered_json{{"setting", setting}}};
}

/**
 * Names an instrument's state.
 *
 * @param state the state
 *
 * @return its name in the API
 */
[[nodiscard]] std::string_view state_name(InstrumentState state) {
  static constexpr std::array<std::string_view, 5> names{"open", "busy", "sweeping", "disconnected", "closed"};
  return names.at(std::to_underlying(state));
}

/**
 * Finds a parameter.
 *
 * @param params the request's parameters
 * @param name the parameter
 *
 * @return the value, or nullptr when it is left out
 */
[[nodiscard]] ordered_json const *find(ordered_json const &params, char const *name) {
  auto const value = params.find(name);
  return value == params.end() ? nullptr : &*value;
}

/**
 * Reads a string parameter that must be given.
 *
 * @param params the request's parameters
 * @param name the parameter
 *
 * @return the value
 *
 * @throws Failure invalid_argument when it is missing or not a string
 */
[[nodiscard]] std::string const &text_param(ordered_json const &params, char const *name) {
  ordered_json const *const value = find(params, name);
  if(value == nullptr || !value->is_string()) {
    throw Failure{Code::invalid_argument, std::string{name} + " must be a string"};
  }
  return value->get_ref<std::string const &>();
}

/**
 * Writes a message.
 *
 * @param message the message
 *
 * @return its text; bytes of a device's text that are no UTF-8 become U+FFFD instead of failing
 */
[[nodiscard]] std::string text(ordered_json const &message) { return message.dump(-1, ' ', false, ordered_json::error_handler_t::replace); }

static_assert(std::endian::native == std::endian::little, "trace levels are written as they are in memory");

/**
 * Writes the levels of a trace as the data of a binary frame.
 *
 * @param levels the levels
 *
 * @return little-endian float32 values
 */
[[nodiscard]] std::string levels_bytes(std::vector<float> const &levels) {
  std::string bytes(levels.size() * sizeof(float), '\0');
  if(!levels.empty()) { // an empty vector's data may be nullptr, which memcpy does not take
    std::memcpy(bytes.data(), levels.data(), bytes.size());
  }
  return bytes;
}

/**
 * Writes the start of a binary frame: the header length, the header, and spaces up to a multiple of 4 bytes.
 *
 * @param header the header
 *
 * @return the bytes before the data
 */
[[nodiscard]] std::string frame_head(ordered_json const &header) {
  std::string const body = text(header);
  auto const length = static_cast<std::uint32_t>(body.size());
  std::string head(sizeof(length), '\0');
  std::memcpy(head.data(), &length, sizeof(length));
  head += body;
  head.resize((head.size() + 3) / 4 * 4, ' ');
  return head;
}

/**
 * Reads the ENBW over the RBW of an instrument's filter once, for the traces' enbw_hz.
 *
 * @param instrument the instrument, which nothing else calls now
 *
 * @return the ratio, NaN when the instrument does not tell it
 */
[[nodiscard]] double enbw_ratio(Instrument const &instrument) {
  std::optional<Spectrum> const spectrum = instrument.spectrum();
  std::expected<SpectrumLimits, Error> const limits = spectrum.has_value() ? spectrum->limits() : std::unexpected{Error{}};
  return limits.has_value() ? limits->limits.rbw_enbw_ratio : std::numeric_limits<double>::quiet_NaN();
}

/**
 * Writes an address as it appears in a URL's host.
 *
 * @param address the address; an IPv4 address mapped to IPv6 counts as IPv4
 *
 * @return the address, an IPv6 address in brackets
 */
[[nodiscard]] std::string url_host(asio::ip::address address) {
  if(address.is_v6() && address.to_v6().is_v4_mapped()) {
    address = asio::ip::make_address_v4(asio::ip::v4_mapped, address.to_v6());
  }
  return address.is_v6() ? "[" + address.to_string() + "]" : address.to_string();
}

/**
 * Tells whether an authority (a Host header, or an Origin after its scheme) names this engine.
 *
 * @param authority the host, with the port or without it
 * @param names the engine's host names and addresses, lowercase, IPv6 addresses in brackets
 * @param port the engine's port
 *
 * @return whether the host is one of the names and the port, when given, is the engine's
 */
[[nodiscard]] bool is_own_authority(std::string_view authority, std::vector<std::string> const &names, std::uint16_t port) {
  std::string_view host = authority;
  // the port follows the last colon, unless that colon is inside an IPv6 address's brackets
  if(auto const colon = authority.rfind(':'); colon != std::string_view::npos && authority.find(']', colon) == std::string_view::npos &&
                                              (authority.starts_with('[') || authority.find(':') == colon)) {
    host = authority.substr(0, colon);
    if(authority.substr(colon + 1) != std::to_string(port)) {
      return false;
    }
  }
  std::string lower{host};
  std::ranges::transform(lower, lower.begin(),
                         [](char letter) { return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter; });
  return std::ranges::contains(names, lower);
}

/**
 * Finds the GUI's file that an HTTP request asks for.
 *
 * @param root the GUI's directory, empty for none
 * @param target the request's target; its query is ignored, and / names index.html
 *
 * @return the file, or nothing when it is no regular file inside root, after resolving `..` and links
 */
[[nodiscard]] std::optional<std::filesystem::path> gui_file(std::filesystem::path const &root, std::string_view target) {
  target = target.substr(0, target.find('?'));
  if(root.empty() || !target.starts_with('/')) {
    return std::nullopt;
  }
  std::error_code error;
  std::filesystem::path const base = std::filesystem::canonical(root, error);
  if(error) {
    return std::nullopt;
  }
  std::filesystem::path const file = std::filesystem::weakly_canonical(base / (target == "/" ? "index.html" : target.substr(1)), error);
  std::filesystem::path const inside = file.lexically_relative(base);
  if(error || inside.empty() || *inside.begin() == ".." || !std::filesystem::is_regular_file(file, error)) {
    return std::nullopt;
  }
  return file;
}

/**
 * Names the media type of a GUI file.
 *
 * @param file the file
 *
 * @return the type for its extension, application/octet-stream for an unknown one
 */
[[nodiscard]] std::string_view content_type(std::filesystem::path const &file) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> types{{
      {".html", "text/html; charset=utf-8"},
      {".js", "text/javascript; charset=utf-8"},
      {".css", "text/css; charset=utf-8"},
      {".svg", "image/svg+xml"},
  }};
  auto const found = std::ranges::find(types, file.extension().string(), &std::pair<std::string_view, std::string_view>::first);
  return found == types.end() ? "application/octet-stream" : found->second;
}

} // namespace

struct Server::Impl {
  struct Session;

  // Where the answer to a request goes; a request without an ID is a notification and gets none.
  struct Reply {
    std::weak_ptr<Session> session;
    ordered_json id;
    bool wanted = true;

    /**
     * Sends the result, when the session is still there.
     *
     * @param result the result
     */
    void result(ordered_json result) const;

    /**
     * Sends the error, when the session is still there.
     *
     * @param failure the error
     */
    void error(Failure const &failure) const;
  };

  // What a session keeps for an instrument: markers, measurements and limit lines with the lists as the client sent them, reference
  // traces and the trace math.
  struct View {
    std::vector<Marker> markers;
    ordered_json marker_list = ordered_json::array();
    std::vector<Measurement> measurements;
    ordered_json measurement_list = ordered_json::array();
    std::vector<LimitLine> limits;
    ordered_json limit_list = ordered_json::array();
    std::map<std::string, std::shared_ptr<Trace const>> references;
    std::string math_reference; // subtracted from every trace; empty for none
    double math_offset_db = 0;
  };

  // A trace as a session sees it: after its trace math, with what the session computes on it.
  struct Shown {
    std::shared_ptr<Trace const> trace;
    ordered_json results; // markers, measurements, limits, and math and unit when the math applies
  };

  // A frame to write: text, or a binary one with its data after the head.
  struct Frame {
    std::string head;
    std::shared_ptr<std::string const> data; // nullptr in a text frame
  };

  // A connection: the TLS handshake, the HTTP request that opens the WebSocket, then the session, until the socket closes.
  struct Session : std::enable_shared_from_this<Session> {
    /**
     * Takes a connection.
     *
     * @param server the server
     * @param socket the connection
     * @param id the session's ID
     */
    Session(Impl &server, tcp::socket socket, ClientId id);

    /** Makes the TLS handshake when the server has TLS, then reads the HTTP request. */
    void start();

    /** Reads the HTTP request and opens the WebSocket. */
    void read_request();

    /**
     * Opens the WebSocket, or answers with an HTTP error.
     *
     * @param error the result of reading the request
     */
    void upgrade(beast::error_code error);

    /** Answers an HTTP request that opens no WebSocket with one of the GUI's files, or not_found. */
    void serve_file();

    /**
     * Answers the HTTP request with an error and closes.
     *
     * @param status the status
     */
    void refuse(http::status status);

    /**
     * Writes the answer to the HTTP request and closes.
     *
     * @param response the answer
     */
    void respond(std::shared_ptr<http::response<http::string_body>> response);

    /** Reads the next message; the session ends when reading fails. */
    void read();

    /**
     * Queues a text frame.
     *
     * @param text the message
     */
    void send(std::string text);

    /**
     * Tells whether another trace frame may be queued: a client that does not keep up loses trace frames, never answers.
     *
     * @return false while the most pending trace frames wait
     */
    [[nodiscard]] bool has_room_for_trace() const;

    /**
     * Queues a binary trace frame.
     *
     * @param head the bytes before the data
     * @param data the levels, shared by the sessions that get the same trace
     */
    void send_trace(std::string head, std::shared_ptr<std::string const> data);

    /** Writes the first queued frame. */
    void write();

    /** Closes the connection; the pending reads and writes fail. */
    void close();

    Impl &server;
    WebSocket stream;
    beast::flat_buffer buffer;
    http::request<http::string_body> request;
    std::deque<Frame> outbox; // text frames are unbounded; trace frames are bounded by has_room_for_trace
    std::size_t pending_traces = 0;
    ClientId id;
    std::string name;                   // the session's ID in the API
    std::string client;                 // what the client calls itself
    std::map<std::string, View> views;  // by instrument ID
    std::string peer;                   // the client's address
    bool remote = true;                 // the client is on another machine: its address is not the one it reached
    std::vector<std::string> own_names; // what Host and Origin may name: the engine's names and the address reached
    std::string role;                   // the role of the token of session.hello
    bool authenticated = false;
  };

  // The failed hellos from an address.
  struct FailedHellos {
    unsigned count = 0;
    std::chrono::steady_clock::time_point last;
  };

  // An open instrument.
  struct Entry {
    std::string id;
    std::string address;
    Identity identity;
    std::shared_ptr<InstrumentControl> control;
    std::optional<ClientId> controller;
    bool remote_outputs = false;                                      // agent and remote clients may switch its outputs on
    double rbw_enbw_ratio = std::numeric_limits<double>::quiet_NaN(); // read when it opened
    std::shared_ptr<Trace const> framed;                              // the trace whose levels are in levels
    std::shared_ptr<std::string const> levels;
    std::shared_ptr<Trace const> latest; // the last trace sent to any client, for markers.set and markers.peaks
  };

  // A client's stream of the traces of an instrument.
  struct Subscription {
    ClientId session;
    std::string instrument;
    SubscriptionId handle;     // at the control thread
    std::uint64_t sent = 0;    // the frames delivered, which is also the next sequence
    std::uint64_t dropped = 0; // the traces that a slow client did not get
  };
  using Subscriptions = std::map<std::string, Subscription>;

  using Method = std::function<void(Impl &impl, Session &session, Reply const &reply, ordered_json const &params)>;

  /**
   * Listens and starts the event loop.
   *
   * @param options where to listen, the tokens and the certificate
   */
  explicit Impl(ServerOptions const &options);

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;

  /** Closes the connections, waits for the worker, stops the loop and closes the instruments. */
  ~Impl();

  /** Accepts the next connection. */
  void accept();

  /**
   * Handles a text frame of a session.
   *
   * @param session the session
   * @param text the frame
   */
  void handle(Session &session, std::string_view text);

  /**
   * Ends a session: releases its control and aborts its requests.
   *
   * @param session the session
   */
  void leave(Session &session);

  /**
   * Sends a notification to every session that said hello.
   *
   * @param method the notification
   * @param params its parameters
   */
  void broadcast(std::string_view method, ordered_json params);

  /**
   * Describes who controls an instrument, as control.changed does.
   *
   * @param controller the controlling session
   *
   * @return session and client, or null
   */
  [[nodiscard]] ordered_json controller_json(std::optional<ClientId> controller) const;

  /**
   * Finds the instrument a request names.
   *
   * @param params the request's parameters, with id
   *
   * @return the instrument
   *
   * @throws Failure unknown_instrument
   */
  [[nodiscard]] Entry &instrument(ordered_json const &params);

  /**
   * Makes a callback for the control thread that describes the result there and answers in the loop.
   *
   * @param reply where the answer goes
   * @param describe makes the result's JSON from the value
   *
   * @return the callback
   */
  template <class T, class Describe>
  [[nodiscard]] Done<T> answer(Reply reply, Describe describe, std::string_view (*names)(std::uint64_t) noexcept = setting_name);

  /**
   * Adds an instrument that the worker opened, and answers the requests that waited for it.
   *
   * @param address the address
   * @param opened the instrument, or why it could not be opened
   */
  void finish_open(std::string const &address, std::expected<Entry, Error> opened);

  /**
   * Describes an instrument as instrument.open returns it.
   *
   * @param entry the instrument
   *
   * @return id, identity and capabilities
   */
  [[nodiscard]] static ordered_json opened_json(Entry const &entry);

  /**
   * Finds the role of a token: the operator token for a local client, or one of the token store.
   *
   * @param session the session that presents it
   * @param given the token
   *
   * @return the role, and the label of a stored token; nothing for a token that is not valid
   */
  [[nodiscard]] std::optional<std::pair<std::string, std::string>> role_of(Session const &session, std::string_view given) const;

  /**
   * session.hello: checks the API version and the token, and authenticates the session with the token's role.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void hello(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * plugins.list: the plugins and the refused modules.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void list_plugins(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * instruments.discover: asks every driver on the worker.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void discover(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * instruments.list: the open instruments.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void list_instruments(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * instrument.open: opens an address on the worker, or returns the instrument open at it.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void open(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * instrument.close: closes an instrument the session controls, on the worker.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void close(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * instrument.abort: the controller aborts everything, another client its own requests.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void abort(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * control.take: takes control, from another client only with force.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void take_control(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * control.release: gives control up.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void release_control(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * spectrum.limits: the limits for the current settings.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void limits(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * spectrum.settings: the settings as the instrument has them.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void settings(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * spectrum.configure: applies the given settings; needs control.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void configure(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * settings.describe: the descriptors of the device settings.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void describe_settings(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * settings.get: the value of a device setting.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void get_setting(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * settings.set: sets a device setting, which needs control, and tells every session.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void set_setting(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * source.limits: the signal source's limits.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void source_limits(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * source.settings: the signal source's settings.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void source_settings(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * source.configure: applies the signal source's settings under the safety limits; needs control, and switching an output on needs a
   * local script or operator, or the instrument's remote_outputs.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void configure_source(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * safety.get: the safety limits of an instrument.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void get_safety(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * safety.set: changes the safety limits of an instrument; only a local operator may.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void set_safety(Session &session, Reply const &reply, ordered_json const &params);

  /**
   * Switches the outputs of an instrument off, as the engine does when its controller changes, and tells every session.
   *
   * @param entry the instrument
   * @param why for the log
   */
  void switch_outputs_off(Entry const &entry, std::string const &why);

  /**
   * Handles a mode switch of an instrument: the subscriptions of a capability that is no longer usable end, and every session is told.
   *
   * @param id the instrument
   * @param capabilities those usable now
   */
  void mode_changed(std::string const &id, std::vector<std::string> const &capabilities);

  /**
   * spectrum.acquire: the next trace of the current settings.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void acquire(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * spectrum.subscribe: sends every trace of the instrument to the session as a binary frame, at most max_rate_hz times per second.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void subscribe(Session &session, Reply const &reply, ordered_json const &params);
  /**
   * spectrum.unsubscribe: ends a subscription of the session.
   *
   * @param session the session that asks
   * @param reply where the answer goes
   * @param params the request's parameters
   *
   * @throws Failure when the request is refused
   */
  void unsubscribe(Session &session, Reply const &reply, ordered_json const &params);

  /**
   * Shows a trace to a session: applies its trace math and computes its markers, measurements and limit lines of the instrument.
   *
   * @param session the session, nullptr when it has ended
   * @param entry the instrument
   * @param trace the trace
   *
   * @return the trace as shown, the same one without math, and the results as the API writes them in a trace
   */
  [[nodiscard]] static Shown show(Session const *session, Entry const &entry, std::shared_ptr<Trace const> const &trace);

  /**
   * Computes one kind of a session's results on the latest trace sent to any client.
   *
   * @param session the session
   * @param entry the instrument
   * @param key markers, measurements or limits
   *
   * @return the values as the API writes them, or only their names when there is no trace yet
   */
  [[nodiscard]] static ordered_json latest_values(Session const &session, Entry const &entry, char const *key);

  /**
   * Handles markers.set, measurements.set and limits.set: replaces one of the session's lists of an instrument.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   * @param key the parameter and result: markers, measurements or limits
   */
  void set_list(Session &session, Reply const &reply, ordered_json const &params, char const *key);

  /**
   * Handles markers.get, measurements.get and limits.get: answers one of the session's lists of an instrument and its values.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   * @param key the result: markers, measurements or limits
   */
  void get_list(Session &session, Reply const &reply, ordered_json const &params, char const *key);

  /**
   * Handles references.store: keeps the latest trace sent to any client as a named reference of the session.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   */
  void store_reference(Session &session, Reply const &reply, ordered_json const &params);

  /**
   * Handles references.get, references.list and references.delete.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   * @param action get, list or delete
   */
  void use_reference(Session &session, Reply const &reply, ordered_json const &params, std::string_view action);

  /**
   * Handles trace_math.set and trace_math.get.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   * @param is_set whether the request sets the math
   */
  void trace_math(Session &session, Reply const &reply, ordered_json const &params, bool is_set);

  /**
   * Handles markers.peaks: lists the peaks of the latest trace, after the session's trace math.
   *
   * @param session the requesting session
   * @param reply where the answer goes
   * @param params the request's parameters
   */
  void peaks(Session &session, Reply const &reply, ordered_json const &params);

  /**
   * Sends a trace to a subscriber, or drops it when the session has too many frames pending.
   *
   * @param id the subscription
   * @param trace the trace
   */
  void deliver(std::string const &id, std::shared_ptr<Trace const> const &trace);

  /**
   * Ends a subscription.
   *
   * @param subscription the subscription
   * @param reason what subscription.ended tells the subscriber, empty for no notification
   *
   * @return the next subscription
   */
  Subscriptions::iterator end_subscription(Subscriptions::iterator subscription, std::string_view reason);

  asio::io_context loop; // everything below is used on the loop thread only, except the worker
  asio::executor_work_guard<asio::io_context::executor_type> work{loop.get_executor()};
  asio::thread_pool worker{1}; // discovers, opens and closes, which may take seconds; one thread keeps them in order
  tcp::acceptor acceptor{loop};
#ifdef RFBENCH_TLS
  std::optional<asio::ssl::context> tls;
#endif
  bool is_secure = false; // TLS on every connection
  double max_output_level_dbm;
  bool remote_outputs;
  std::string token;
  std::filesystem::path token_file;
  std::filesystem::path gui_directory;
  std::string host_name = asio::ip::host_name();
  std::map<std::string, FailedHellos> failed_hellos; // by address
  std::uint16_t port = 0;
  ClientId last_session = 0;
  std::map<ClientId, std::shared_ptr<Session>> sessions;
  std::map<std::string, Entry> instruments; // by ID
  Subscriptions subscriptions;              // by ID
  std::uint64_t last_subscription = 0;
  std::map<std::string, std::vector<Reply>> opening;        // the open requests waiting for an address
  std::map<std::string, unsigned, std::less<>> last_number; // by driver, for the IDs
  std::thread thread;                                       // runs the loop
};

namespace {

/**
 * Makes the instruments' state notification.
 *
 * @param id the instrument
 * @param address its address
 * @param opened whether it was opened or closed
 *
 * @return the parameters of instruments.changed
 */
[[nodiscard]] ordered_json changed_json(std::string const &id, std::string const &address, bool opened) {
  return {{"id", id}, {"address", address}, {"opened", opened}};
}

} // namespace

void Server::Impl::Reply::result(ordered_json result) const {
  if(auto const target = session.lock(); wanted && target != nullptr) {
    target->send(text(ordered_json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}));
  }
}

void Server::Impl::Reply::error(Failure const &failure) const {
  if(auto const target = session.lock(); wanted && target != nullptr) {
    ordered_json error{{"code", std::to_underlying(failure.code)}, {"message", failure.what()}};
    if(!failure.data.is_null()) {
      error["data"] = failure.data;
    }
    target->send(text(ordered_json{{"jsonrpc", "2.0"}, {"id", id}, {"error", std::move(error)}}));
  }
}

Server::Impl::Session::Session(Impl &server, tcp::socket socket, ClientId id)
    : server{server}, stream{[&] -> WebSocket {
#ifdef RFBENCH_TLS
        if(server.tls.has_value()) {
          return WebSocket{std::in_place_type<TlsWebSocket>, std::move(socket), *server.tls};
        }
#endif
        return WebSocket{std::in_place_type<PlainWebSocket>, std::move(socket)};
      }()},
      id{id}, name{"s-" + std::to_string(id)} {
  std::visit(
      [this](auto &websocket) {
        tcp::socket &connection = beast::get_lowest_layer(websocket).socket();
        boost::system::error_code peer_error;
        boost::system::error_code local_error;
        std::string const from = url_host(connection.remote_endpoint(peer_error).address());
        std::string const to = url_host(connection.local_endpoint(local_error).address());
        peer = from;
        remote = peer_error || local_error || from != to; // a connection from this machine comes from the address it reached
        std::string own_host = this->server.host_name;
        std::ranges::transform(own_host, own_host.begin(),
                               [](char letter) { return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter; });
        own_names = {"localhost", "127.0.0.1", "[::1]", to, own_host, own_host + ".local"};
      },
      stream);
}

void Server::Impl::Session::start() {
  std::visit(
      [this](auto &websocket) {
        beast::get_lowest_layer(websocket).expires_after(upgrade_timeout);
#ifdef RFBENCH_TLS
        if constexpr(std::is_same_v<std::remove_cvref_t<decltype(websocket)>, TlsWebSocket>) {
          websocket.next_layer().async_handshake(asio::ssl::stream_base::server, [self = shared_from_this()](beast::error_code error) {
            if(error) {
              self->server.leave(*self);
              return;
            }
            self->read_request();
          });
          return;
        }
#endif
        read_request();
      },
      stream);
}

void Server::Impl::Session::read_request() {
  std::visit(
      [this](auto &websocket) {
        http::async_read(websocket.next_layer(), buffer, request,
                         [self = shared_from_this()](beast::error_code error, std::size_t) { self->upgrade(error); });
      },
      stream);
}

void Server::Impl::Session::upgrade(beast::error_code error) {
  if(error) {
    server.leave(*this);
    return;
  }
  // a page whose name resolves to this machine (DNS rebinding) names its own host, not the engine's
  if(!is_own_authority(request[http::field::host], own_names, server.port)) {
    refuse(http::status::forbidden);
    return;
  }
  if(!websocket::is_upgrade(request)) {
    serve_file();
    return;
  }
  if(request.target() != "/api") {
    refuse(http::status::not_found);
    return;
  }
  // a browser page of another origin must not reach the engine through the user's browser
  if(auto const origin = request.find(http::field::origin); origin != request.end()) {
    std::string_view const scheme = server.is_secure ? "https://" : "http://";
    std::string_view const value = origin->value();
    if(!value.starts_with(scheme) || !is_own_authority(value.substr(scheme.size()), own_names, server.port)) {
      refuse(http::status::forbidden);
      return;
    }
  }
  std::visit(
      [this](auto &websocket) {
        beast::get_lowest_layer(websocket).expires_never();
        websocket.set_option(websocket::stream_base::timeout::suggested(beast::role_type::server));
        websocket.read_message_max(largest_request);
        websocket.async_accept(request, [self = shared_from_this()](beast::error_code accept_error) {
          if(accept_error) {
            self->server.leave(*self);
            return;
          }
          log(RFBENCH_LOG_INFO, self->name + " connected from " + self->peer + (self->remote ? ", another machine" : ""));
          self->read();
        });
      },
      stream);
}

void Server::Impl::Session::serve_file() {
  std::optional<std::filesystem::path> const file =
      request.method() == http::verb::get ? gui_file(server.gui_directory, request.target()) : std::nullopt;
  std::ifstream in;
  if(file.has_value()) {
    in.open(*file, std::ios::binary);
  }
  if(!in.is_open()) {
    refuse(http::status::not_found);
    return;
  }
  auto response = std::make_shared<http::response<http::string_body>>(http::status::ok, request.version());
  response->set(http::field::content_type, content_type(*file));
  response->set(http::field::cache_control, "no-cache"); // a rebuilt GUI shows at the next load
  response->set(http::field::x_content_type_options, "nosniff");
  response->set(http::field::content_security_policy, "default-src 'self'"); // the page holds the token: no script from elsewhere
  // ponytail: the loop thread reads the file, which is fine for the GUI's few small files on a local disk
  response->body().assign(std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{});
  respond(std::move(response));
}

void Server::Impl::Session::refuse(http::status status) {
  auto response = std::make_shared<http::response<http::string_body>>(status, request.version());
  response->set(http::field::content_type, "text/plain");
  response->body() = std::string{http::obsolete_reason(status)} + "\n";
  respond(std::move(response));
}

void Server::Impl::Session::respond(std::shared_ptr<http::response<http::string_body>> response) {
  // ponytail: one request per connection; keep-alive when the GUI loads more than a few files
  response->keep_alive(false);
  response->prepare_payload();
  std::visit(
      [this, &response](auto &websocket) {
        http::async_write(websocket.next_layer(), *response, [self = shared_from_this(), response](beast::error_code, std::size_t) {
          self->close();
          self->server.leave(*self);
        });
      },
      stream);
}

void Server::Impl::Session::read() {
  std::visit(
      [this](auto &websocket) {
        websocket.async_read(buffer, [self = shared_from_this(), &websocket](beast::error_code error, std::size_t) {
          if(error) {
            self->server.leave(*self);
            return;
          }
          if(websocket.got_text()) {
            self->server.handle(*self, beast::buffers_to_string(self->buffer.data()));
          } else {
            Reply{.session = self, .id = nullptr, .wanted = true}.error({Code::invalid_request, "requests are text frames"});
          }
          self->buffer.consume(self->buffer.size());
          self->read();
        });
      },
      stream);
}

void Server::Impl::Session::send(std::string text) {
  outbox.push_back({.head = std::move(text), .data = nullptr});
  if(outbox.size() == 1) {
    write();
  }
}

bool Server::Impl::Session::has_room_for_trace() const { return pending_traces < most_pending_traces; }

void Server::Impl::Session::send_trace(std::string head, std::shared_ptr<std::string const> data) {
  ++pending_traces;
  outbox.push_back({.head = std::move(head), .data = std::move(data)});
  if(outbox.size() == 1) {
    write();
  }
}

void Server::Impl::Session::write() {
  Frame const &frame = outbox.front(); // stays in the queue until its write ends
  std::array<asio::const_buffer, 2> const buffers{asio::buffer(frame.head), frame.data == nullptr ? asio::const_buffer{} : asio::buffer(*frame.data)};
  std::visit(
      [this, &frame, &buffers](auto &websocket) {
        websocket.binary(frame.data != nullptr);
        websocket.async_write(buffers, [self = shared_from_this()](beast::error_code error, std::size_t) {
          if(error) {
            return; // the read fails too and ends the session
          }
          if(self->outbox.front().data != nullptr) {
            --self->pending_traces;
          }
          self->outbox.pop_front();
          if(!self->outbox.empty()) {
            self->write();
          }
        });
      },
      stream);
}

void Server::Impl::Session::close() {
  std::visit([](auto &websocket) { beast::get_lowest_layer(websocket).close(); }, stream);
}

Server::Impl::Impl(ServerOptions const &options)
    : is_secure{!options.certificate.empty()}, max_output_level_dbm{options.max_output_level_dbm}, remote_outputs{options.remote_outputs},
      token{options.token}, token_file{options.token_file}, gui_directory{options.gui_directory} {
  boost::system::error_code error;
  auto const address = asio::ip::make_address(options.address, error);
  if(error) {
    throw std::invalid_argument{options.address + " is no IP address"};
  }
  if(!is_secure && !address.is_loopback()) {
    throw std::invalid_argument{"listening on " + options.address + ", which is not a loopback address, needs TLS"};
  }
  if(is_secure) {
#ifdef RFBENCH_TLS
    tls.emplace(asio::ssl::context::tls_server);
    std::ignore = SSL_CTX_set_min_proto_version(tls->native_handle(), TLS1_3_VERSION); // a known version is always accepted
    // no session tickets: connections last, and a ticket that a client reads while it writes its first request from another
    // thread (Python's websockets) can lose that request
    std::ignore = SSL_CTX_set_num_tickets(tls->native_handle(), 0);
    tls->use_certificate_chain_file(options.certificate.string());
    tls->use_private_key_file(options.private_key.string(), asio::ssl::context::pem);
#else
    throw std::invalid_argument{"this rfb is built without OpenSSL, so it cannot listen with TLS"};
#endif
  }
  tcp::endpoint const endpoint{address, options.port};
  acceptor.open(endpoint.protocol());
  acceptor.set_option(asio::socket_base::reuse_address{true});
  acceptor.bind(endpoint);
  acceptor.listen();
  port = acceptor.local_endpoint().port();
  accept();
  thread = std::thread{[this] { loop.run(); }};
}

Server::Impl::~Impl() {
  asio::post(loop, [this] {
    acceptor.close();
    for(auto const &[id, session] : sessions) {
      session->close();
    }
  });
  worker.join(); // its last results post into the loop, which still runs
  work.reset();
  thread.join();
  instruments.clear(); // closing them posts state changes into the stopped loop, which drops them
}

void Server::Impl::accept() {
  acceptor.async_accept([this](beast::error_code error, tcp::socket socket) {
    if(!acceptor.is_open()) {
      return;
    }
    if(error) {
      log(RFBENCH_LOG_WARNING, "accepting a connection failed: " + error.message());
    } else {
      auto const session = std::make_shared<Session>(*this, std::move(socket), ++last_session);
      sessions.emplace(session->id, session);
      session->start();
    }
    accept();
  });
}

void Server::Impl::handle(Session &session, std::string_view text) {
  Reply reply{.session = session.weak_from_this(), .id = nullptr, .wanted = true};
  ordered_json const message = ordered_json::parse(text, nullptr, false);
  if(message.is_discarded()) {
    reply.error({Code::parse_error, "the message is not JSON"});
    return;
  }
  if(!message.is_object()) {
    reply.error({Code::invalid_request, "a request is a JSON object"}); // ponytail: no batches
    return;
  }
  if(ordered_json const *const id = find(message, "id"); id == nullptr) {
    reply.wanted = false;
  } else if(id->is_number() || id->is_string() || id->is_null()) {
    reply.id = *id;
  } else {
    reply.error({Code::invalid_request, "id must be a number or a string"});
    return;
  }
  ordered_json const *const version = find(message, "jsonrpc");
  ordered_json const *const method = find(message, "method");
  if(version == nullptr || *version != "2.0" || method == nullptr || !method->is_string()) {
    reply.error({Code::invalid_request, "a request has jsonrpc \"2.0\" and a method"});
    return;
  }
  // a handler that takes one more argument, bound to it
  auto const with = [](auto handler, auto argument) {
    return Method{
        [=](Impl &impl, Session &session, Reply const &reply, ordered_json const &params) { (impl.*handler)(session, reply, params, argument); }};
  };
  static std::map<std::string_view, Method> const methods{
      {"session.hello", &Impl::hello},
      {"plugins.list", &Impl::list_plugins},
      {"instruments.discover", &Impl::discover},
      {"instruments.list", &Impl::list_instruments},
      {"instrument.open", &Impl::open},
      {"instrument.close", &Impl::close},
      {"instrument.abort", &Impl::abort},
      {"control.take", &Impl::take_control},
      {"control.release", &Impl::release_control},
      {"spectrum.limits", &Impl::limits},
      {"spectrum.settings", &Impl::settings},
      {"spectrum.configure", &Impl::configure},
      {"settings.describe", &Impl::describe_settings},
      {"settings.get", &Impl::get_setting},
      {"settings.set", &Impl::set_setting},
      {"spectrum.acquire", &Impl::acquire},
      {"source.limits", &Impl::source_limits},
      {"source.settings", &Impl::source_settings},
      {"source.configure", &Impl::configure_source},
      {"safety.get", &Impl::get_safety},
      {"safety.set", &Impl::set_safety},
      {"spectrum.subscribe", &Impl::subscribe},
      {"spectrum.unsubscribe", &Impl::unsubscribe},
      {"markers.set", with(&Impl::set_list, "markers")},
      {"markers.get", with(&Impl::get_list, "markers")},
      {"markers.peaks", &Impl::peaks},
      {"measurements.set", with(&Impl::set_list, "measurements")},
      {"measurements.get", with(&Impl::get_list, "measurements")},
      {"limits.set", with(&Impl::set_list, "limits")},
      {"limits.get", with(&Impl::get_list, "limits")},
      {"references.store", &Impl::store_reference},
      {"references.get", with(&Impl::use_reference, std::string_view{"get"})},
      {"references.list", with(&Impl::use_reference, std::string_view{"list"})},
      {"references.delete", with(&Impl::use_reference, std::string_view{"delete"})},
      {"trace_math.set", with(&Impl::trace_math, true)},
      {"trace_math.get", with(&Impl::trace_math, false)},
  };
  std::string const &name = method->get_ref<std::string const &>();
  static ordered_json const no_params = ordered_json::object();
  ordered_json const *const params = find(message, "params");
  try {
    if(params != nullptr && !params->is_object()) {
      throw Failure{Code::invalid_argument, "params must be an object"};
    }
    if(!session.authenticated && name != "session.hello") {
      throw Failure{Code::not_authenticated, "session.hello comes first"};
    }
    auto const handler = methods.find(name);
    if(handler == methods.end()) {
      throw Failure{Code::method_not_found, "no method " + name};
    }
    handler->second(*this, session, reply, params == nullptr ? no_params : *params);
  } catch(Failure const &failure) {
    reply.error(failure);
  } catch(ordered_json::exception const &error) {
    reply.error({Code::invalid_argument, error.what()});
  }
}

void Server::Impl::leave(Session &session) {
  if(sessions.erase(session.id) == 0) {
    return;
  }
  if(session.authenticated) {
    log(RFBENCH_LOG_INFO, session.name + " ended");
  }
  for(auto subscription = subscriptions.begin(); subscription != subscriptions.end();) {
    subscription = subscription->second.session == session.id ? end_subscription(subscription, {}) : std::next(subscription);
  }
  for(auto &[id, entry] : instruments) {
    entry.control->abort(session.id);
    if(entry.controller == session.id) {
      entry.controller.reset();
      switch_outputs_off(entry, session.name + " ended");
      broadcast("control.changed", {{"id", id}, {"controller", nullptr}});
    }
  }
}

void Server::Impl::broadcast(std::string_view method, ordered_json params) {
  std::string const message = text(ordered_json{{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
  for(auto const &[id, session] : sessions) {
    if(session->authenticated) {
      session->send(message);
    }
  }
}

ordered_json Server::Impl::controller_json(std::optional<ClientId> controller) const {
  auto const session = controller.has_value() ? sessions.find(*controller) : sessions.end();
  if(session == sessions.end()) {
    return nullptr;
  }
  return {
      {"session", session->second->name}, {"client", session->second->client}, {"role", session->second->role}, {"remote", session->second->remote}};
}

Server::Impl::Entry &Server::Impl::instrument(ordered_json const &params) {
  std::string const &id = text_param(params, "id");
  auto const entry = instruments.find(id);
  if(entry == instruments.end()) {
    throw Failure{Code::unknown_instrument, "no instrument " + id};
  }
  return entry->second;
}

ordered_json Server::Impl::opened_json(Entry const &entry) {
  Identity const &identity = entry.identity;
  return {{"id", entry.id},
          {"identity",
           {{"vendor", identity.vendor},
            {"model", identity.model},
            {"serial", identity.serial},
            {"firmware", identity.firmware},
            {"options", identity.options}}},
          {"capabilities", identity.capabilities}};
}

template <class T, class Describe> Done<T> Server::Impl::answer(Reply reply, Describe describe, std::string_view (*names)(std::uint64_t) noexcept) {
  return [this, reply = std::move(reply), describe = std::move(describe), names](std::expected<T, Error> result) mutable {
    asio::post(loop, [reply = std::move(reply), described = result.transform(describe), names] {
      if(described.has_value()) {
        reply.result(*described);
      } else {
        reply.error(failure_of(described.error(), names));
      }
    });
  };
}

std::optional<std::pair<std::string, std::string>> Server::Impl::role_of(Session const &session, std::string_view given) const {
  // the operator token of the engine file is for this machine: a client elsewhere presents a token of the store
  if(!session.remote && !token.empty() && is_same_secret(given, token)) {
    return std::pair{std::string{"operator"}, std::string{}};
  }
  if(token_file.empty()) {
    return std::nullopt;
  }
  try {
    // ponytail: the loop thread reads the store at every hello, so that rfb token takes effect at once; the store is small
    std::optional<StoredToken> const found = find_token(token_file, given);
    return found.has_value() ? std::optional{std::pair{found->role, found->label}} : std::nullopt;
  } catch(std::exception const &error) {
    log(RFBENCH_LOG_WARNING, error.what());
    return std::nullopt;
  }
}

void Server::Impl::hello(Session &session, Reply const &reply, ordered_json const &params) {
  ordered_json const *const api = find(params, "api");
  if(api == nullptr || !api->is_number_integer()) {
    throw Failure{Code::invalid_argument, "api must be an integer"};
  }
  std::string const &given = text_param(params, "token");
  auto const now = std::chrono::steady_clock::now();
  // ponytail: the addresses that failed are pruned at every hello, which stays cheap while few addresses fail
  std::erase_if(failed_hellos, [&](auto const &failed) { return now - failed.second.last >= hello_lockout; });
  if(auto const failed = failed_hellos.find(session.peer); failed != failed_hellos.end() && failed->second.count >= most_failed_hellos) {
    throw Failure{Code::not_authenticated, "too many tokens that are not valid came from this address; it may try again in a minute"};
  }
  std::optional<std::pair<std::string, std::string>> const role = role_of(session, given);
  if(!role.has_value()) {
    FailedHellos &failed = failed_hellos[session.peer];
    ++failed.count;
    failed.last = now;
    log(RFBENCH_LOG_WARNING, session.name + " from " + session.peer + " presented a token that is not valid");
    throw Failure{Code::not_authenticated, "the token is not valid"};
  }
  failed_hellos.erase(session.peer);
  if(*api != api_major) {
    throw Failure{Code::unsupported_api_version, "the engine speaks API version " + std::to_string(api_major), {{"supported", {api_major}}}};
  }
  if(ordered_json const *const client = find(params, "client"); client != nullptr) {
    session.client = client->get<std::string>();
  }
  session.role = role->first;
  session.authenticated = true;
  log(RFBENCH_LOG_INFO, session.name + " is " + session.client + " with the role " + session.role +
                            (role->second.empty() ? " of the engine file" : " of the token " + role->second) +
                            (session.remote ? ", from another machine" : ""));
  reply.result({{"engine", {{"version", version()}}},
                {"api", {{"major", api_major}, {"minor", api_minor}}},
                {"role", session.role},
                {"session", session.name}});
}

void Server::Impl::list_plugins(Session &session, Reply const &reply, ordered_json const &params) {
  std::ignore = session;
  std::ignore = params;
  ordered_json list = ordered_json::array();
  for(PluginInfo const &plugin : plugins()) {
    list.push_back({{"name", plugin.name}, {"version", plugin.version}, {"origin", plugin.origin}});
  }
  reply.result({{"plugins", std::move(list)}, {"errors", plugin_errors()}});
}

void Server::Impl::discover(Session &session, Reply const &reply, ordered_json const &params) {
  std::ignore = session;
  std::ignore = params;
  asio::post(worker, [this, reply] {
    ordered_json devices = ordered_json::array();
    for(DeviceInfo const &device : rfbench::discover()) {
      devices.push_back({{"address", device.address},
                         {"driver", device.driver},
                         {"vendor", device.vendor},
                         {"model", device.model},
                         {"serial", device.serial},
                         {"label", device.label}});
    }
    asio::post(loop, [reply, devices = std::move(devices)] { reply.result({{"devices", devices}}); });
  });
}

void Server::Impl::list_instruments(Session &session, Reply const &reply, ordered_json const &params) {
  std::ignore = session;
  std::ignore = params;
  ordered_json list = ordered_json::array();
  for(auto const &[id, entry] : instruments) {
    ordered_json item = opened_json(entry);
    item["address"] = entry.address;
    item["state"] = state_name(entry.control->state());
    item["controller"] = controller_json(entry.controller);
    list.push_back(std::move(item));
  }
  reply.result({{"instruments", std::move(list)}});
}

void Server::Impl::open(Session &session, Reply const &reply, ordered_json const &params) {
  std::ignore = session;
  std::string const &address = text_param(params, "address");
  for(auto const &[id, entry] : instruments) {
    if(entry.address == address) {
      reply.result(opened_json(entry));
      return;
    }
  }
  auto const [waiting, first] = opening.try_emplace(address);
  waiting->second.push_back(reply);
  if(!first) {
    return; // the first request opens it for all
  }
  std::string const driver = address.substr(0, address.find(':'));
  std::string id = driver + "-" + std::to_string(++last_number[driver]);
  asio::post(worker, [this, address, id = std::move(id)] {
    std::expected<Entry, Error> opened = Instrument::open(address).and_then([&](Instrument instrument) {
      return instrument.identity().transform([&](Identity identity) {
        auto on_state = [this, id](InstrumentState state) {
          asio::post(loop, [this, id, state] { broadcast("instrument.state", {{"id", id}, {"state", state_name(state)}}); });
        };
        auto on_mode_changed = [this, id](std::vector<std::string> capabilities) {
          asio::post(loop, [this, id, capabilities = std::move(capabilities)] { mode_changed(id, capabilities); });
        };
        double const ratio = enbw_ratio(instrument);
        auto control = std::make_shared<InstrumentControl>(std::move(instrument), std::move(on_state), std::move(on_mode_changed));
        control->set_max_output_level(max_output_level_dbm);
        return Entry{.id = id,
                     .address = address,
                     .identity = std::move(identity),
                     .control = std::move(control),
                     .controller = std::nullopt,
                     .remote_outputs = remote_outputs,
                     .rbw_enbw_ratio = ratio,
                     .framed = nullptr,
                     .levels = nullptr,
                     .latest = nullptr};
      });
    });
    asio::post(loop, [this, address, opened = std::move(opened)] mutable { finish_open(address, std::move(opened)); });
  });
}

void Server::Impl::finish_open(std::string const &address, std::expected<Entry, Error> opened) {
  std::vector<Reply> const waiting = std::move(opening.extract(address).mapped());
  if(!opened.has_value()) {
    log(RFBENCH_LOG_WARNING, "opening " + address + " failed: " + opened.error().message);
    for(Reply const &reply : waiting) {
      reply.error(failure_of(opened.error()));
    }
    return;
  }
  std::string const id = opened->id;
  Entry const &entry = instruments.emplace(id, *std::move(opened)).first->second;
  log(RFBENCH_LOG_INFO, "opened " + address + " as " + id);
  for(Reply const &reply : waiting) {
    reply.result(opened_json(entry));
  }
  broadcast("instruments.changed", changed_json(id, address, true));
}

void Server::Impl::close(Session &session, Reply const &reply, ordered_json const &params) {
  Entry &entry = instrument(params);
  if(entry.controller != session.id) {
    throw Failure{Code::not_controller, "closing needs control"};
  }
  for(auto subscription = subscriptions.begin(); subscription != subscriptions.end();) {
    subscription = subscription->second.instrument == entry.id ? end_subscription(subscription, "closed") : std::next(subscription);
  }
  for(auto &[client, other] : sessions) {
    other->views.erase(entry.id);
  }
  asio::post(worker, [this, reply, entry = std::move(instruments.extract(entry.id).mapped())] {
    entry.control->close();
    asio::post(loop, [this, reply, id = entry.id, address = entry.address] {
      log(RFBENCH_LOG_INFO, "closed " + id);
      reply.result(nullptr);
      broadcast("instruments.changed", changed_json(id, address, false));
    });
  });
}

void Server::Impl::abort(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  if(entry.controller == session.id) {
    entry.control->abort();
  } else {
    entry.control->abort(session.id);
  }
  reply.result(nullptr);
}

void Server::Impl::take_control(Session &session, Reply const &reply, ordered_json const &params) {
  Entry &entry = instrument(params);
  ordered_json const *const force = find(params, "force");
  if(force != nullptr && !force->is_boolean()) {
    throw Failure{Code::invalid_argument, "force must be true or false"};
  }
  if(entry.controller == session.id) {
    reply.result(nullptr);
    return;
  }
  if(entry.controller.has_value() && (force == nullptr || !force->get<bool>())) {
    throw Failure{Code::in_use, "another client controls the instrument", controller_json(entry.controller)};
  }
  if(entry.controller.has_value() && session.role == "agent") {
    throw Failure{Code::not_permitted, "the agent role may not take control from another client", controller_json(entry.controller)};
  }
  if(entry.controller.has_value()) {
    switch_outputs_off(entry, session.name + " took control");
  }
  entry.controller = session.id;
  reply.result(nullptr);
  broadcast("control.changed", {{"id", entry.id}, {"controller", controller_json(entry.controller)}});
}

void Server::Impl::release_control(Session &session, Reply const &reply, ordered_json const &params) {
  Entry &entry = instrument(params);
  if(entry.controller != session.id) {
    throw Failure{Code::not_controller, "the client does not control the instrument"};
  }
  entry.controller.reset();
  switch_outputs_off(entry, session.name + " released control");
  reply.result(nullptr);
  broadcast("control.changed", {{"id", entry.id}, {"controller", nullptr}});
}

void Server::Impl::limits(Session &session, Reply const &reply, ordered_json const &params) {
  instrument(params).control->limits(session.id, answer<SpectrumLimits>(reply, [](SpectrumLimits const &limits) { return limits_json(limits); }));
}

void Server::Impl::settings(Session &session, Reply const &reply, ordered_json const &params) {
  instrument(params).control->settings(session.id, answer<RfbenchSpectrumSettings>(reply, [](RfbenchSpectrumSettings const &applied) {
                                         return ordered_json{{"applied", applied_json(applied)}};
                                       }));
}

void Server::Impl::configure(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  if(ordered_json const *const dry_run = find(params, "dry_run"); dry_run != nullptr && *dry_run != false) {
    throw Failure{Code::unsupported, "dry_run is not supported yet"};
  }
  if(entry.controller != session.id) {
    throw Failure{Code::not_controller, "configuring needs control"};
  }
  ordered_json const *const settings = find(params, "settings");
  if(settings == nullptr || !settings->is_object()) {
    throw Failure{Code::invalid_argument, "settings must be an object"};
  }
  // the settings left out keep their values, so the request is made from the current ones on the control thread
  auto describe = [](RfbenchSpectrumSettings const &applied) { return ordered_json{{"applied", applied_json(applied)}}; };
  InstrumentControl *const control = entry.control.get(); // the callback runs while the instrument is open
  ClientId const client = session.id;
  control->settings(client, [control, client, settings = *settings,
                             done = answer<RfbenchSpectrumSettings>(reply, describe)](std::expected<RfbenchSpectrumSettings, Error> current) mutable {
    auto const request = current.and_then([&](RfbenchSpectrumSettings const &now) { return parse_settings(settings, now); });
    if(!request.has_value()) {
      done(std::unexpected{request.error()});
      return;
    }
    control->configure(client, *request, std::move(done));
  });
}

void Server::Impl::describe_settings(Session &session, Reply const &reply, ordered_json const &params) {
  instrument(params).control->describe_settings(session.id,
                                                answer<std::vector<SettingDescriptor>>(reply, [](std::vector<SettingDescriptor> const &descriptors) {
                                                  ordered_json list = ordered_json::array();
                                                  for(SettingDescriptor const &descriptor : descriptors) {
                                                    list.push_back(descriptor_json(descriptor));
                                                  }
                                                  return ordered_json{{"settings", std::move(list)}};
                                                }));
}

void Server::Impl::get_setting(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  entry.control->get_setting(session.id, text_param(params, "name"), answer<RfbenchValue>(reply, [](RfbenchValue const &value) {
                               ordered_json result = ordered_json::object();
                               if(ordered_json json = value_json(value); !json.is_null()) {
                                 result["value"] = std::move(json);
                               }
                               return result;
                             }));
}

void Server::Impl::set_setting(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  std::string const &name = text_param(params, "name");
  ordered_json const *const value = find(params, "value");
  if(value == nullptr) {
    throw Failure{Code::invalid_argument, "value is missing"};
  }
  if(entry.controller != session.id) {
    throw Failure{Code::not_controller, "changing a device setting needs control"};
  }
  if(session.role == "agent") {
    throw Failure{Code::not_permitted, "the agent role may change no device settings", {{"setting", name}}};
  }
  // the value's type is the descriptor's, so the request is made on the control thread after the descriptors are read
  InstrumentControl *const control = entry.control.get(); // the callback runs while the instrument is open
  ClientId const client = session.id;
  auto done = answer<RfbenchValue>(reply, [this, id = entry.id, name](RfbenchValue const &applied) {
    asio::post(loop,
               [this, id, name, value = value_json(applied)] { broadcast("settings.changed", {{"id", id}, {"name", name}, {"value", value}}); });
    ordered_json result = ordered_json::object();
    if(ordered_json json = value_json(applied); !json.is_null()) {
      result["applied"] = std::move(json);
    }
    return result;
  });
  bool const may_switch_outputs = !session.remote || entry.remote_outputs;
  control->describe_settings(client, [this, reply, may_switch_outputs, control, client, name, value = *value,
                                      done = std::move(done)](std::expected<std::vector<SettingDescriptor>, Error> described) mutable {
    if(described.has_value() && !may_switch_outputs) {
      auto const found = std::ranges::find(*described, name, &SettingDescriptor::name);
      if(found != described->end() && (found->flags & RFBENCH_SETTING_OUTPUT) != 0) {
        asio::post(loop, [reply, name] {
          reply.error({Code::not_permitted, "a client on another machine may not change an output of this instrument", {{"setting", name}}});
        });
        return;
      }
    }
    auto const request = described.and_then([&](std::vector<SettingDescriptor> const &descriptors) -> std::expected<RfbenchValue, Error> {
      auto const found = std::ranges::find(descriptors, name, &SettingDescriptor::name);
      if(found == descriptors.end()) {
        return std::unexpected{Error{.status = RFBENCH_ERROR_UNSUPPORTED, .field = 0, .message = "the instrument has no setting " + name}};
      }
      return parse_value(value, *found);
    });
    if(!request.has_value()) {
      done(std::unexpected{request.error()});
      return;
    }
    control->set_setting(client, name, *request, std::move(done));
  });
}

void Server::Impl::source_limits(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  entry.control->source_limits(session.id, answer<RfbenchSignalSourceLimits>(
                                               reply,
                                               [max_dbm = entry.control->max_output_level()](RfbenchSignalSourceLimits const &limits) {
                                                 ordered_json json = source_limits_json(limits);
                                                 json["max_level_dbm"] = max_dbm;
                                                 return json;
                                               },
                                               source_setting_name));
}

void Server::Impl::source_settings(Session &session, Reply const &reply, ordered_json const &params) {
  instrument(params).control->source_settings(
      session.id,
      answer<RfbenchSignalSourceSettings>(
          reply, [](RfbenchSignalSourceSettings const &applied) { return ordered_json{{"applied", source_json(applied)}}; }, source_setting_name));
}

void Server::Impl::configure_source(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  if(ordered_json const *const dry_run = find(params, "dry_run"); dry_run != nullptr && *dry_run != false) {
    throw Failure{Code::unsupported, "dry_run is not supported yet"};
  }
  if(entry.controller != session.id) {
    throw Failure{Code::not_controller, "configuring the source needs control"};
  }
  ordered_json const *const settings = find(params, "settings");
  auto const request = parse_source(settings == nullptr ? ordered_json(nullptr) : *settings);
  if(!request.has_value()) {
    throw failure_of(request.error(), source_setting_name);
  }
  bool const switches_on = (request->fields & RFBENCH_SOURCE_OUTPUT) != 0 && request->output_on;
  if(switches_on && (session.role == "agent" || session.remote) && !entry.remote_outputs) {
    throw Failure{
        Code::not_permitted, "an agent or a client on another machine may not switch the outputs of this instrument on", {{"setting", "output_on"}}};
  }
  entry.control->configure_source(session.id, *request,
                                  answer<RfbenchSignalSourceSettings>(
                                      reply,
                                      [this, id = entry.id](RfbenchSignalSourceSettings const &applied) {
                                        ordered_json json = source_json(applied);
                                        asio::post(loop, [this, id, json] { broadcast("source.changed", {{"id", id}, {"applied", json}}); });
                                        return ordered_json{{"applied", std::move(json)}};
                                      },
                                      source_setting_name));
}

void Server::Impl::get_safety(Session &session, Reply const &reply, ordered_json const &params) {
  std::ignore = session;
  Entry const &entry = instrument(params);
  reply.result({{"max_output_level_dbm", entry.control->max_output_level()}, {"remote_outputs", entry.remote_outputs}});
}

void Server::Impl::set_safety(Session &session, Reply const &reply, ordered_json const &params) {
  Entry &entry = instrument(params);
  if(session.role != "operator" || session.remote) {
    throw Failure{Code::not_permitted, "only an operator on the engine's machine may change the safety limits"};
  }
  ordered_json const *const level = find(params, "max_output_level_dbm");
  ordered_json const *const remote = find(params, "remote_outputs");
  if(level != nullptr && (!level->is_number() || !std::isfinite(level->get<double>()))) {
    throw Failure{Code::invalid_argument, "max_output_level_dbm must be a number", {{"setting", "max_output_level_dbm"}}};
  }
  if(remote != nullptr && !remote->is_boolean()) {
    throw Failure{Code::invalid_argument, "remote_outputs must be true or false", {{"setting", "remote_outputs"}}};
  }
  if(level != nullptr) {
    entry.control->set_max_output_level(level->get<double>());
  }
  if(remote != nullptr) {
    entry.remote_outputs = remote->get<bool>();
  }
  log(RFBENCH_LOG_INFO, session.name + " set the safety limits of " + entry.id + ": " + std::format("{:g}", entry.control->max_output_level()) +
                            " dBm, remote outputs " + (entry.remote_outputs ? "allowed" : "refused"));
  get_safety(session, reply, params);
}

void Server::Impl::switch_outputs_off(Entry const &entry, std::string const &why) {
  if(!entry.control->has_outputs()) {
    return;
  }
  entry.control->outputs_off([this, id = entry.id, why](std::expected<void, Error> result) {
    asio::post(loop, [this, id, why, result = std::move(result)] {
      if(!result.has_value()) {
        log(RFBENCH_LOG_WARNING, "switching the outputs of " + id + " off failed (" + why + "): " + result.error().message);
        return;
      }
      log(RFBENCH_LOG_INFO, "switched the outputs of " + id + " off: " + why);
      broadcast("source.changed", {{"id", id}, {"applied", {{"output_on", false}}}});
    });
  });
}

void Server::Impl::mode_changed(std::string const &id, std::vector<std::string> const &capabilities) {
  if(!instruments.contains(id)) {
    return;
  }
  if(!std::ranges::contains(capabilities, std::string_view{RFBENCH_SPECTRUM_V1})) {
    for(auto subscription = subscriptions.begin(); subscription != subscriptions.end();) {
      subscription = subscription->second.instrument == id ? end_subscription(subscription, "mode_changed") : std::next(subscription);
    }
  }
  broadcast("instrument.mode_changed", {{"id", id}, {"capabilities", capabilities}});
}

void Server::Impl::acquire(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  ordered_json const *const timeout = find(params, "timeout_s");
  if(timeout != nullptr && (!timeout->is_number() || timeout->get<double>() < 0)) {
    throw Failure{Code::invalid_argument, "timeout_s must be a number of seconds"};
  }
  double const timeout_s = std::min(timeout == nullptr ? default_acquire_timeout_s : timeout->get<double>(), longest_acquire_timeout_s);
  entry.control->acquire(session.id, std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::duration<double>{timeout_s}),
                         [this, reply, id = entry.id](std::expected<std::shared_ptr<Trace const>, Error> result) {
                           asio::post(loop, [this, reply, id, result = std::move(result)] {
                             if(!result.has_value()) {
                               reply.error(failure_of(result.error()));
                               return;
                             }
                             auto const entry = instruments.find(id);
                             if(entry == instruments.end()) {
                               reply.error({Code::disconnected, "the instrument was closed"});
                               return;
                             }
                             entry->second.latest = *result;
                             Shown shown = show(reply.session.lock().get(), entry->second, *result);
                             ordered_json trace = trace_json(*shown.trace, entry->second.rbw_enbw_ratio);
                             trace.update(shown.results);
                             reply.result({{"trace", std::move(trace)}});
                           });
                         });
}

Server::Impl::Shown Server::Impl::show(Session const *session, Entry const &entry, std::shared_ptr<Trace const> const &trace) {
  Shown shown{.trace = trace,
              .results = {{"markers", ordered_json::array()}, {"measurements", ordered_json::array()}, {"limits", ordered_json::array()}}};
  if(session == nullptr) {
    return shown;
  }
  auto const found = session->views.find(entry.id);
  if(found == session->views.end()) {
    return shown;
  }
  View const &view = found->second;
  auto const reference = view.references.find(view.math_reference);
  bool const has_reference = reference != view.references.end();
  if(has_reference || view.math_offset_db != 0) {
    if(std::optional<Trace> math = apply_math(*trace, has_reference ? reference->second.get() : nullptr, view.math_offset_db); math.has_value()) {
      shown.trace = std::make_shared<Trace const>(*std::move(math));
      shown.results["math"] = {{"offset_db", view.math_offset_db}};
      if(has_reference) {
        shown.results["math"]["reference"] = view.math_reference;
        shown.results["unit"] = "db";
      }
    }
  }
  double const enbw = enbw_hz(*shown.trace, entry.rbw_enbw_ratio);
  shown.results["markers"] = markers_json(evaluate(view.markers, *shown.trace, enbw));
  shown.results["measurements"] = measurements_json(evaluate(view.measurements, *shown.trace, enbw));
  shown.results["limits"] = limits_json(evaluate(view.limits, *shown.trace));
  return shown;
}

void Server::Impl::set_list(Session &session, Reply const &reply, ordered_json const &params, char const *key) {
  Entry const &entry = instrument(params);
  ordered_json const *const given = find(params, key);
  ordered_json const list = given == nullptr ? ordered_json{} : *given;
  std::string_view const kind = key;
  View &view = session.views[entry.id];
  std::expected<void, Error> parsed;
  if(kind == "markers") {
    parsed = parse_markers(list).transform([&](std::vector<Marker> markers) { view.markers = std::move(markers); });
  } else if(kind == "measurements") {
    parsed = parse_measurements(list).transform([&](std::vector<Measurement> measurements) { view.measurements = std::move(measurements); });
  } else {
    parsed = parse_limits(list).transform([&](std::vector<LimitLine> lines) { view.limits = std::move(lines); });
  }
  if(!parsed.has_value()) {
    throw failure_of(parsed.error());
  }
  (kind == "markers" ? view.marker_list : kind == "measurements" ? view.measurement_list : view.limit_list) = list;
  reply.result({{key, latest_values(session, entry, key)}});
}

void Server::Impl::get_list(Session &session, Reply const &reply, ordered_json const &params, char const *key) {
  Entry const &entry = instrument(params);
  ordered_json list = ordered_json::array();
  if(auto const found = session.views.find(entry.id); found != session.views.end()) {
    std::string_view const kind = key;
    View const &view = found->second;
    list = kind == "markers" ? view.marker_list : kind == "measurements" ? view.measurement_list : view.limit_list;
  }
  reply.result({{key, std::move(list)}, {"values", latest_values(session, entry, key)}});
}

ordered_json Server::Impl::latest_values(Session const &session, Entry const &entry, char const *key) {
  if(entry.latest != nullptr) {
    return show(&session, entry, entry.latest).results[key];
  }
  ordered_json named = ordered_json::array(); // no trace yet: each has a name and no value
  if(auto const found = session.views.find(entry.id); found != session.views.end()) {
    std::string_view const kind = key;
    View const &view = found->second;
    for(ordered_json const &item : kind == "markers" ? view.marker_list : kind == "measurements" ? view.measurement_list : view.limit_list) {
      named.push_back({{"name", item["name"]}});
    }
  }
  return named;
}

void Server::Impl::store_reference(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  std::string const &name = text_param(params, "name");
  if(name.empty()) {
    throw Failure{Code::invalid_argument, "a reference needs a name"};
  }
  if(entry.latest == nullptr) {
    throw Failure{Code::invalid_argument, "there is no trace to store yet"};
  }
  View &view = session.views[entry.id];
  if(!view.references.contains(name) && view.references.size() >= max_references) {
    throw Failure{Code::invalid_argument, "a session keeps at most " + std::to_string(max_references) + " references of an instrument"};
  }
  view.references[name] = entry.latest;
  reply.result({{"trace", trace_json(*entry.latest, entry.rbw_enbw_ratio)}});
}

void Server::Impl::use_reference(Session &session, Reply const &reply, ordered_json const &params, std::string_view action) {
  Entry const &entry = instrument(params);
  View &view = session.views[entry.id];
  if(action == "list") {
    ordered_json names = ordered_json::array();
    for(auto const &[name, trace] : view.references) {
      names.push_back(name);
    }
    reply.result({{"references", std::move(names)}});
    return;
  }
  std::string const &name = text_param(params, "name");
  auto const found = view.references.find(name);
  if(found == view.references.end()) {
    throw Failure{Code::invalid_argument, "the session has no reference " + name};
  }
  if(action == "get") {
    reply.result({{"trace", trace_json(*found->second, entry.rbw_enbw_ratio)}});
    return;
  }
  view.references.erase(found);
  if(view.math_reference == name) {
    view.math_reference.clear();
  }
  reply.result(nullptr);
}

void Server::Impl::trace_math(Session &session, Reply const &reply, ordered_json const &params, bool is_set) {
  Entry const &entry = instrument(params);
  View &view = session.views[entry.id];
  if(is_set) {
    ordered_json const *const reference = find(params, "reference");
    ordered_json const *const offset = find(params, "offset_db");
    if(reference != nullptr && !reference->is_string()) {
      throw Failure{Code::invalid_argument, "reference must be a string"};
    }
    if(offset != nullptr && !(offset->is_number() && std::isfinite(offset->get<double>()))) {
      throw Failure{Code::invalid_argument, "offset_db must be a number"};
    }
    std::string const name = reference == nullptr ? std::string{} : reference->get<std::string>();
    if(!name.empty() && !view.references.contains(name)) {
      throw Failure{Code::invalid_argument, "the session has no reference " + name};
    }
    view.math_reference = name;
    view.math_offset_db = offset == nullptr ? 0.0 : offset->get<double>();
  }
  ordered_json math{{"offset_db", view.math_offset_db}};
  if(!view.math_reference.empty()) {
    math["reference"] = view.math_reference;
  }
  reply.result(std::move(math));
}

void Server::Impl::peaks(Session &session, Reply const &reply, ordered_json const &params) {
  Entry const &entry = instrument(params);
  ordered_json const *const count = find(params, "count");
  ordered_json const *const threshold = find(params, "threshold");
  ordered_json const *const excursion = find(params, "excursion_db");
  if(count != nullptr && !(count->is_number_unsigned() && count->get<std::size_t>() > 0)) {
    throw Failure{Code::invalid_argument, "count must be a positive integer"};
  }
  if(threshold != nullptr && !threshold->is_number()) {
    throw Failure{Code::invalid_argument, "threshold must be a number"};
  }
  if(excursion != nullptr && !(excursion->is_number() && excursion->get<double>() >= 0)) {
    throw Failure{Code::invalid_argument, "excursion_db must be a number of at least 0"};
  }
  if(entry.latest == nullptr) {
    reply.result({{"peaks", ordered_json::array()}});
    return;
  }
  reply.result(
      {{"peaks", peaks_json(find_peaks(*show(&session, entry, entry.latest).trace, count == nullptr ? default_peak_count : count->get<std::size_t>(),
                                       threshold == nullptr ? std::nullopt : std::optional{threshold->get<double>()},
                                       excursion == nullptr ? default_excursion_db : excursion->get<double>()))}});
}

void Server::Impl::subscribe(Session &session, Reply const &reply, ordered_json const &params) {
  Entry &entry = instrument(params);
  ordered_json const *const rate = find(params, "max_rate_hz");
  double const max_rate_hz = rate == nullptr ? default_max_rate_hz : (rate->is_number() ? rate->get<double>() : 0.0);
  if(!(max_rate_hz > 0)) {
    throw Failure{Code::invalid_argument, "max_rate_hz must be a positive number"};
  }
  auto const interval =
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::duration<double>{std::min(1 / max_rate_hz, longest_acquire_timeout_s)});
  std::string id = "sub-" + std::to_string(++last_subscription);
  // The rate limit drops traces on the control thread, before they reach the loop; a dropped trace is no frame and has no sequence.
  SubscriptionId const handle = entry.control->subscribe(
      [this, id, interval, next = std::chrono::steady_clock::time_point{}](std::shared_ptr<Trace const> const &trace) mutable {
        auto const now = std::chrono::steady_clock::now();
        if(now < next) {
          return;
        }
        next = std::max(next + interval, now);
        asio::post(loop, [this, id, trace] { deliver(id, trace); });
      });
  subscriptions.emplace(id, Subscription{.session = session.id, .instrument = entry.id, .handle = handle, .sent = 0, .dropped = 0});
  reply.result({{"subscription", std::move(id)}});
}

void Server::Impl::unsubscribe(Session &session, Reply const &reply, ordered_json const &params) {
  auto const subscription = subscriptions.find(text_param(params, "subscription"));
  if(subscription == subscriptions.end() || subscription->second.session != session.id) {
    throw Failure{Code::invalid_argument, "the session has no such subscription"};
  }
  end_subscription(subscription, {});
  reply.result(nullptr);
}

void Server::Impl::deliver(std::string const &id, std::shared_ptr<Trace const> const &trace) {
  auto const found = subscriptions.find(id);
  auto const session = found == subscriptions.end() ? sessions.end() : sessions.find(found->second.session);
  if(session == sessions.end()) {
    return; // ended after the trace was posted
  }
  Subscription &subscription = found->second;
  Entry &entry = instruments.at(subscription.instrument); // a subscription ends before its instrument does
  entry.latest = trace;
  if(!session->second->has_room_for_trace()) {
    ++subscription.dropped;
    return;
  }
  Shown shown = show(session->second.get(), entry, trace);
  std::shared_ptr<std::string const> data;
  if(shown.trace != trace) {
    data = std::make_shared<std::string const>(levels_bytes(shown.trace->levels) + levels_bytes(shown.trace->negative_levels));
  } else {
    if(entry.framed != trace) {
      entry.framed = trace;
      entry.levels = std::make_shared<std::string const>(levels_bytes(trace->levels) + levels_bytes(trace->negative_levels));
    }
    data = entry.levels;
  }
  ordered_json header{{"type", "trace"}, {"subscription", id}, {"sequence", subscription.sent++}, {"points", trace->levels.size()}};
  header.update(trace_header_json(*shown.trace, entry.rbw_enbw_ratio));
  header.update(shown.results);
  session->second->send_trace(frame_head(header), std::move(data));
}

Server::Impl::Subscriptions::iterator Server::Impl::end_subscription(Subscriptions::iterator subscription, std::string_view reason) {
  auto const &[id, ended] = *subscription;
  if(auto const entry = instruments.find(ended.instrument); entry != instruments.end()) {
    entry->second.control->unsubscribe(ended.handle);
  }
  if(ended.dropped > 0) {
    log(RFBENCH_LOG_INFO, id + " dropped " + std::to_string(ended.dropped) + " traces of a client that did not keep up");
  }
  if(auto const session = sessions.find(ended.session); !reason.empty() && session != sessions.end()) {
    session->second->send(
        text(ordered_json{{"jsonrpc", "2.0"}, {"method", "subscription.ended"}, {"params", {{"subscription", id}, {"reason", reason}}}}));
  }
  return subscriptions.erase(subscription);
}

Server::Server(ServerOptions const &options) : impl{std::make_unique<Impl>(options)} {}

Server::~Server() = default;

std::uint16_t Server::port() const noexcept { return impl->port; }

} // namespace rfbench
