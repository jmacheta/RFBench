#include "rfbench/server/http_server.hpp"
#include "rfbench/device/mutex.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "civetweb.h"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/sigmf.hpp"
#include "rfbench/server/logging.hpp"

namespace rfbench::server {
namespace {

// The opcode is in the low four bits of a frame's first byte.
constexpr unsigned const websocket_opcode_mask = 0xFU;
constexpr unsigned const websocket_fin = 0x80U;
// The largest message the protocol takes is a 16 MiB file as base64.
constexpr std::size_t const max_message_bytes = std::size_t{32} << 20U;

struct WsClient {
  ClientId id;
  std::shared_ptr<SendQueue> queue;
  std::string peer;                     // "<address>:<port>" at connect
  struct mg_connection *conn = nullptr; // owned by civetweb; valid until the close handler returns
  std::atomic_bool stopping{false};
  std::jthread sender;
  std::string fragments; // of the message under way; a browser splits a large one into several frames
  bool fragmented = false;
};

/** "<address>:<port>", or "unknown" when civetweb holds no request information. */
std::string peer_of(struct mg_connection *conn) {
  auto const *const info = mg_get_request_info(conn);
  if(info == nullptr) {
    return "unknown";
  }
  return std::string{info->remote_addr} + ":" + std::to_string(info->remote_port);
}

std::string header_of(struct mg_connection const *conn, char const *name) {
  char const *const value = mg_get_header(conn, name);
  std::string text = value == nullptr ? "" : value;
  std::ranges::transform(text, text.begin(),
                         [](char letter) { return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter; });
  return text;
}

/** An address, or a name nobody can register: a foreign page may point a name of its own at 127.0.0.1. */
bool names_this_computer(std::string const &host) {
  std::string_view const name = std::string_view{host}.substr(0, host.starts_with('[') ? host.find(']') + 1 : host.find(':'));
  return name.starts_with('[') || name.ends_with(".local") || !name.contains('.') || name.find_first_not_of("0123456789.") == std::string_view::npos;
}

/** Only pages of this server; a program that is no browser sends no Origin. Returns 0 to take the connection. */
int refuse_foreign_page(struct mg_connection const *conn, void * /*cbdata*/) {
  std::string const origin = header_of(conn, "Origin");
  if(origin.empty()) {
    return 0;
  }
  std::string const host = header_of(conn, "Host");
  bool const loopback = std::string_view{mg_get_request_info(conn)->remote_addr}.starts_with("127.");
  if((origin == "http://" + host || origin == "https://" + host) && (!loopback || names_this_computer(host))) {
    return 0;
  }
  logging::server_log(device::Level::warning,
                      "refused a page of " + nlohmann::json(origin).dump(-1, ' ', true, nlohmann::json::error_handler_t::replace));
  return 1;
}

constexpr int http_ok = 200;
constexpr int http_not_found = 404;

// A directory of the user's files that the server hands out by name.
struct Download {
  char const *prefix{};
  char const *directory{};
  std::array<std::string_view, 2> extensions{};
};

constexpr std::array<Download, 2> downloads{{
    {.prefix = "/recordings/", .directory = "recordings", .extensions = {device::sigmf_data_extension, device::sigmf_meta_extension}},
    {.prefix = "/monitors/", .directory = "monitors", .extensions = {".jsonl", ".jsonl"}},
}};

/** GET <prefix><name><extension> of a Download in `cbdata`; any other path under the prefix is 404. Returns the status sent. */
int send_file(struct mg_connection *conn, void *cbdata) {
  auto const &from = *static_cast<Download const *>(cbdata);
  std::string_view file{mg_get_request_info(conn)->local_uri};
  file.remove_prefix(std::string_view{from.prefix}.size());
  bool const known = std::ranges::any_of(from.extensions, [&](std::string_view extension) { return file.ends_with(extension); });
  std::error_code failed;
  if(known && device::is_safe_file_name(file)) {
    // Canonical, because civetweb refuses a path with a short (8.3) name in it on Windows.
    auto const path = std::filesystem::canonical(device::recording_path(device::user_data_directory(from.directory), file, ""), failed);
    if(std::filesystem::is_regular_file(path, failed)) {
      std::u8string const utf8 = path.u8string(); // as civetweb takes a path on every system
      mg_send_mime_file2(conn, std::string{utf8.begin(), utf8.end()}.c_str(), "application/octet-stream", "Content-Disposition: attachment\r\n");
      return http_ok;
    }
  }
  mg_send_http_error(conn, http_not_found, "%s", "there is no such file"); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): civetweb's API
  return http_not_found;
}

} // namespace

class HttpServer::Impl {
public:
  Impl(DeviceManager &manager, mg_context *ctx, std::uint16_t port) : manager(manager), ctx(ctx), bound_port(port) {}
  ~Impl();
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;

  [[nodiscard]] std::uint16_t port() const { return bound_port; }

private:
  static void ws_ready(struct mg_connection *conn, void *cbdata);
  static int ws_data(struct mg_connection *conn, int bits, char *data, size_t data_len, void *cbdata);
  static void ws_close(const struct mg_connection *conn, void *cbdata);

  void stop_client(WsClient *client);
  static void send_messages(WsClient &client);

  friend class HttpServer;

  DeviceManager &manager;
  mg_context *ctx;
  std::uint16_t bound_port;
  device::Mutex mutex;
  std::set<WsClient *> clients RFBENCH_GUARDED_BY(mutex);
};

HttpServer::Impl::~Impl() {
  if(ctx != nullptr) {
    mg_stop(ctx); // closes every connection; each close handler stops its client
    ctx = nullptr;
  }
  // A client whose close handler did not run is stopped here, so that no sender thread outlives the server.
  std::vector<WsClient *> left;
  {
    device::Lock const lock{mutex};
    left.assign(clients.begin(), clients.end());
  }
  for(WsClient *client : left) {
    stop_client(client);
  }
}

/** `cbdata` is the HttpServer::Impl. */
void HttpServer::Impl::ws_ready(struct mg_connection *conn, void *cbdata) {
  auto *self = static_cast<Impl *>(cbdata);
  auto *client = new WsClient;
  client->id = self->manager.connect();
  client->queue = self->manager.queue(client->id);
  client->conn = conn;
  client->peer = peer_of(conn); // the connection may be gone when it leaves
  {
    device::Lock const lock{self->mutex};
    self->clients.insert(client);
  }
  mg_set_user_connection_data(conn, client);
  logging::server_log(device::Level::info, "client " + client->id + " connected from " + client->peer);
  client->sender = std::jthread([client] { Impl::send_messages(*client); });
}

/** Invalid JSON is answered here, because the manager takes parsed JSON only. Returns 1 to keep the connection, 0 to close it. */
int HttpServer::Impl::ws_data(struct mg_connection *conn, int bits, char *data, size_t data_len, void *cbdata) {
  auto *self = static_cast<Impl *>(cbdata);
  auto *client = static_cast<WsClient *>(mg_get_user_connection_data(conn));
  if(client == nullptr) {
    return 1;
  }
  unsigned const opcode = static_cast<unsigned>(bits) & websocket_opcode_mask;
  bool const last = (static_cast<unsigned>(bits) & websocket_fin) != 0;
  // The connection stays open for anything else, a ping between the fragments of a message included.
  if(opcode == MG_WEBSOCKET_OPCODE_TEXT) {
    client->fragments.clear();
  } else if(opcode != MG_WEBSOCKET_OPCODE_CONTINUATION || !client->fragmented) {
    return 1;
  }
  if(data_len > max_message_bytes - client->fragments.size()) {
    return 0;
  }
  client->fragments.append(data, data_len);
  client->fragmented = !last;
  if(!last) {
    return 1;
  }
  std::string const payload = std::exchange(client->fragments, {});
  // too deep a value overflows the stack when it is dumped or copied
  auto const message = device::nested_too_deep(payload) ? nlohmann::json(nlohmann::json::value_t::discarded)
                                                        : nlohmann::json::parse(payload, nullptr, false);
  if(message.is_discarded()) {
    client->queue->push_text({{"id", nullptr}, {"error", {{"code", "bad_request"}, {"message", "the message is not valid JSON"}}}});
    return 1;
  }
  try {
    self->manager.request(client->id, message);
  } catch(std::exception const &error) { // civetweb is C: an exception that left this callback would end the server
    logging::server_log(device::Level::error, client->id + ": a request failed: " + error.what());
    client->queue->push_text({{"id", message.contains("id") ? message["id"] : nlohmann::json{}},
                              {"error", {{"code", "device_error"}, {"message", "the server failed at this request"}}}});
  }
  return 1;
}

void HttpServer::Impl::ws_close(const struct mg_connection *conn, void *cbdata) {
  auto *self = static_cast<Impl *>(cbdata);
  auto *client = static_cast<WsClient *>(mg_get_user_connection_data(conn));
  if(client != nullptr) {
    self->stop_client(client);
  }
}

/** The disconnect closes the queue, which lets the sender's pop return so that the join finishes. */
void HttpServer::Impl::stop_client(WsClient *client) {
  client->stopping.store(true);
  manager.disconnect(client->id);
  if(client->sender.joinable()) {
    client->sender.join();
  }
  {
    device::Lock const lock{mutex};
    clients.erase(client);
  }
  logging::server_log(device::Level::info, "client " + client->id + " left " + client->peer);
  delete client;
}

/** Civetweb joins the connection before mg_stop returns, so this never writes to a closing one. */
void HttpServer::Impl::send_messages(WsClient &client) {
  while(!client.stopping.load(std::memory_order_acquire)) {
    auto const message = client.queue->pop(std::chrono::milliseconds(100));
    if(!message.has_value()) {
      // The wait ran out or the queue closed.
      continue;
    }
    if(std::holds_alternative<EncodedFrame>(*message)) {
      auto const &frame = std::get<EncodedFrame>(*message);
      if(std::cmp_less(mg_websocket_write(client.conn, MG_WEBSOCKET_OPCODE_BINARY, frame->data(), frame->size()), frame->size())) {
        break; // the client is gone, or took only a part: nothing may follow a cut message
      }
      continue;
    }
    auto const &text_message = std::get<nlohmann::json>(*message);
    std::string const text = device::json_text(text_message);
    if(std::cmp_less(mg_websocket_write(client.conn, MG_WEBSOCKET_OPCODE_TEXT, text.data(), text.size()), text.size())) {
      break;
    }
  }
}

device::Result<HttpServer> HttpServer::start(DeviceManager &manager, std::string const &bind, std::uint16_t port, std::filesystem::path const &webui,
                                             std::chrono::milliseconds ping, std::chrono::milliseconds send_limit) {
  std::string const listening = bind + ":" + std::to_string(port);
  // Windows: civetweb answers 404 for every file below a short (8.3) path, so it gets the full one.
  std::error_code unresolved;
  auto const full = std::filesystem::weakly_canonical(webui, unresolved);
  std::string const root = (unresolved ? webui : full).string();
  std::string const ping_ms = std::to_string(ping.count());
  std::string const send_limit_ms = std::to_string(send_limit.count());
  // tcp_nodelay: without it a small request or answer waits up to the peer's delayed ACK (~40 ms measured), which
  // would put every command behind frames on the wire.
  // The pings find a client whose network went silent; without them its watches and calibration would last for hours. The request
  // timeout ends a send that makes no progress, behind which the pings of a client that stopped reading would wait.
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,hicpp-avoid-c-arrays,modernize-avoid-c-arrays): mg_start takes a null-terminated C array
  char const *options[] = {"listening_ports",
                           listening.c_str(),
                           "num_threads",
                           "8",
                           "document_root",
                           root.c_str(),
                           "enable_directory_listing",
                           "no",
                           "tcp_nodelay",
                           "1",
                           "websocket_timeout_ms",
                           ping_ms.c_str(),
                           "enable_websocket_ping_pong",
                           "yes",
                           "request_timeout_ms",
                           send_limit_ms.c_str(),
                           nullptr};
  mg_context *ctx = mg_start(nullptr, nullptr, options);
  if(ctx == nullptr) {
    return std::unexpected(device::Error{.code = device::Code::io_error, .message = "civetweb could not listen on " + listening, .id = {}});
  }
  std::array<mg_server_port, 1> bound{};
  if(mg_get_server_ports(ctx, 1, bound.data()) < 1) {
    mg_stop(ctx);
    return std::unexpected(device::Error{.code = device::Code::io_error, .message = "civetweb reports no listening port for " + listening, .id = {}});
  }
  auto impl = std::make_unique<Impl>(manager, ctx, static_cast<std::uint16_t>(bound[0].port));
  for(Download const &from : downloads) {
    // civetweb's cbdata is not const; send_file only reads it
    mg_set_request_handler(ctx, from.prefix, &send_file, const_cast<Download *>(&from)); // NOLINT(cppcoreguidelines-pro-type-const-cast)
  }
  mg_set_websocket_handler(ctx, "/ws", &refuse_foreign_page, &Impl::ws_ready, &Impl::ws_data, &Impl::ws_close, impl.get());
  return HttpServer(std::move(impl));
}

HttpServer::HttpServer(std::unique_ptr<Impl> owned) : impl(std::move(owned)) {}

HttpServer::HttpServer(HttpServer &&) noexcept = default;
HttpServer &HttpServer::operator=(HttpServer &&) noexcept = default;
HttpServer::~HttpServer() = default;

std::uint16_t HttpServer::port() const { return impl->port(); }

} // namespace rfbench::server
