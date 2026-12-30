#ifndef RFBENCH_SERVER_DEVICE_MANAGER_HPP
#define RFBENCH_SERVER_DEVICE_MANAGER_HPP

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/device/runner.hpp"

// The server core: plugin loading, discovery, open and close on a worker pool, one DeviceRunner per device, control
// holders, watcher sets, the per-device cache and the send queue of every client. It knows nothing of the network; a
// WebSocket sits in front of it.

namespace rfbench::server {

// A connected client, as hello answers it.
using ClientId = std::string;

// One encoded binary frame (device::encode_frame), shared by every client that receives it.
using EncodedFrame = std::shared_ptr<std::string const>;

// What leaves the server for one client: a text message or a frame.
using Outgoing = std::variant<nlohmann::json, EncodedFrame>;

/** How a client gets a stream's frames: not at all, the newest one, or all of them in a bounded queue. */
enum class Delivery : std::uint8_t { none, latest, all };

// One client's outgoing messages. Text is never dropped and goes first; per (device, stream) a "latest" stream keeps the
// newest frame, an "all" stream keeps a bounded queue that drops its oldest, and a "none" stream gets nothing.
class SendQueue {
public:
  // The bounds of one "all" queue; the newest frame stays even when it alone is over the byte bound.
  static constexpr std::size_t all_max_frames = 1024;
  static constexpr std::size_t all_max_bytes = std::size_t{64} * 1024 * 1024;

  SendQueue() = default;
  SendQueue(SendQueue const &) = delete;
  SendQueue &operator=(SendQueue const &) = delete;

  /**
   * Queues a text message. A device.values of a device joins the last queued text message of that device, per id.
   *
   * @param message the message, as the sender will dump it
   */
  void push_text(nlohmann::json message);

  /**
   * Queues one frame of a stream: in "latest" mode it replaces the waiting one, in "all" mode it joins the queue.
   *
   * @param device the device id in the frame's header
   * @param stream the stream the frame belongs to
   * @param frame the encoded frame
   * @param running whether it shows a sweep not at its end; in "latest" mode it then replaces no whole sweep that waits
   */
  void push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame, bool running);

  /**
   * Sets what the client wants of one device's streams.
   *
   * @param device the device id
   * @param modes the delivery mode of every stream of that device
   */
  void set_streams(std::string const &device, std::map<device::Id, Delivery> const &modes);

  /**
   * As set_streams(), for the streams that have no mode yet.
   *
   * @param device the device id
   * @param modes the delivery mode of every stream of that device
   */
  void add_streams(std::string const &device, std::map<device::Id, Delivery> const &modes);

  /**
   * Tells whether the client receives the frames of one stream of a device.
   *
   * @param device the device id
   * @param stream the stream
   *
   * @return true when its mode is "latest" or "all"
   */
  [[nodiscard]] bool wants(std::string const &device, device::Id const &stream) const;

  /**
   * Drops the waiting frames of a device and its delivery modes: no frame of it is queued until the modes are set again.
   *
   * @param device the device id
   */
  void forget(std::string const &device);

  /**
   * Waits for the next message: the queued text first in order, then the frames, one stream after another.
   *
   * @param timeout at most this long
   *
   * @return the message, or nullopt on timeout or once the queue is closed
   */
  std::optional<Outgoing> pop(std::chrono::milliseconds timeout);

  /** Closes the queue: pop returns nullopt and what is pushed afterwards is dropped. */
  void close();

private:
  void set_stream(std::string const &device, device::Id const &stream, Delivery mode) RFBENCH_REQUIRES(mutex);

  struct Waiting {
    std::string device;
    device::Id stream;
    std::deque<EncodedFrame> frames;
    std::size_t bytes = 0; // of the frames held
    bool whole = false;    // the newest of them is a whole sweep
  };

  mutable device::Mutex mutex;
  std::condition_variable cv;
  std::deque<nlohmann::json> text RFBENCH_GUARDED_BY(mutex);
  std::vector<Waiting> waiting RFBENCH_GUARDED_BY(mutex); // one per stream that had a frame; kept when empty, so a push allocates nothing
  std::size_t turn RFBENCH_GUARDED_BY(mutex) = 0;         // where pop looks first, one past the stream it took from
  std::map<std::pair<std::string, device::Id>, Delivery> stream_modes RFBENCH_GUARDED_BY(mutex); // per (device, stream)
  bool closed RFBENCH_GUARDED_BY(mutex) = false;
};

// Which plugins run in a process of their own: those whose module has a file rfbench_plugin_<name>.host beside it, the
// overrides (name -> in a host or not) before that. Without a host program every module loads into the server.
struct PluginHosting {
  std::filesystem::path program; // rfb-plugin-host
  std::map<std::string, bool> overrides;
};

// Loads the plugins, runs one DeviceRunner per open device and speaks the protocol to its clients.
class DeviceManager {
public:
  /**
   * Loads every plugin module of the directories and keeps the configured addresses for discovery.
   *
   * @param plugin_dirs the directories to search for rfbench_plugin_*.so
   * @param configured the addresses discovery is given (DiscoveryContext::configured)
   * @param watchdog the watchdog spans of every device's runner; a test lowers them so that an unresponsive device
   * reports within milliseconds
   * @param hosting which plugins run in a host process of their own
   * @param stats_period how often the frame statistics of every watched device are logged
   * @param profiles the directory of the standards' measurement profiles (run.profiles); empty: none
   */
  DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog = {},
                PluginHosting const &hosting = {}, std::chrono::milliseconds stats_period = std::chrono::seconds{10},
                std::filesystem::path const &profiles = {});

  /** Stops the worker pool, then closes and drops every device. */
  ~DeviceManager();

  DeviceManager(DeviceManager const &) = delete;
  DeviceManager &operator=(DeviceManager const &) = delete;

  /** @return the names of the protocol's methods, as request() dispatches them */
  [[nodiscard]] static std::vector<std::string> methods();

  /** @return the names of the protocol's events */
  [[nodiscard]] static std::vector<std::string> events();

  /**
   * The names of the loaded plugins, in the order their modules were loaded.
   *
   * @return the driver names
   */
  [[nodiscard]] std::vector<std::string> plugins() const;

  /**
   * Registers a client and gives it a send queue.
   *
   * @return the client id hello answers with
   */
  [[nodiscard]] ClientId connect();

  /**
   * The queue of a connected client.
   *
   * @param client the client id
   *
   * @return the queue, or null when the client is not connected
   */
  [[nodiscard]] std::shared_ptr<SendQueue> queue(ClientId const &client);

  /**
   * Hands one text message of the protocol to the manager; it never blocks.
   *
   * @param client the client that sent it
   * @param message the message
   */
  void request(ClientId const &client, nlohmann::json const &message);

  /**
   * Removes a client from every watcher set, releases its control and closes its queue.
   *
   * @param client the client that went away
   */
  void disconnect(ClientId const &client);

private:
  class Impl;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::server

#endif
