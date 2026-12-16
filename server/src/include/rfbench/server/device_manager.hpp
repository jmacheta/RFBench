#ifndef RFBENCH_SERVER_DEVICE_MANAGER_HPP
#define RFBENCH_SERVER_DEVICE_MANAGER_HPP

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"
#include "rfbench/device/runner.hpp"

// The server core (doc/server.md#core-api-p4a2): plugin loading, discovery, open and close on a worker pool, one
// DeviceRunner per device, control holders, watcher sets, the per-device cache and the send queue of every client. It
// knows nothing of the network; P4b puts a WebSocket in front of it.

namespace rfbench::server {

// A connected client, as hello answers it.
using ClientId = std::string;

// One encoded binary frame (device::encode_frame), shared by every client that receives it.
using EncodedFrame = std::shared_ptr<std::string const>;

// What leaves the server for one client: a text message or a frame.
using Outgoing = std::variant<nlohmann::json, EncodedFrame>;

// One client's outgoing messages. Text is never dropped; per (device, stream) the newest frame waits, and a frame of a
// stream the client set to "none" is dropped here.
class SendQueue {
public:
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
   * Queues one frame of a stream; a newer frame replaces the one waiting for the same stream.
   *
   * @param device the device id in the frame's header
   * @param stream the stream the frame belongs to
   * @param frame the encoded frame
   */
  void push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame);

  /**
   * Sets what the client wants of one device's streams.
   *
   * @param device the device id
   * @param modes the delivery mode of every stream of that device: "latest", "all" or "none"
   * @param only_new when true, only the streams that have no mode yet are set
   */
  void set_streams(std::string const &device, std::map<device::Id, std::string> const &modes, bool only_new = false);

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
   * Waits for the next message: the queued text first in order, then the frames.
   *
   * @param timeout at most this long
   *
   * @return the message, or nullopt on timeout or once the queue is closed
   */
  std::optional<Outgoing> pop(std::chrono::milliseconds timeout);

  /** Closes the queue: pop returns nullopt and what is pushed afterwards is dropped. */
  void close();

private:
  struct Frame {
    std::string device;
    device::Id stream;
    EncodedFrame bytes;
  };

  mutable std::mutex mutex;
  std::condition_variable cv;
  std::deque<nlohmann::json> text;
  std::deque<Frame> frames;
  std::map<std::pair<std::string, device::Id>, std::string> stream_modes; // per (device, stream): latest, all or none
  bool closed = false;
};

// Loads the plugins, runs one DeviceRunner per open device and speaks the protocol to its clients.
class DeviceManager {
public:
  /**
   * Loads every plugin module of the directories and keeps the configured addresses for discovery.
   *
   * @param plugin_dirs the directories to search for rfbench_plugin_*.so
   * @param configured the addresses discovery is given (DiscoveryContext::configured)
   * @param watchdog the watchdog spans of every device's runner; the default is doc/device_model.md §8's, and a test
   * lowers them so that an unresponsive device reports within milliseconds
   */
  DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured,
                device::WatchdogTiming watchdog = {});

  /** Stops the worker pool, then closes and drops every device. */
  ~DeviceManager();

  DeviceManager(DeviceManager const &) = delete;
  DeviceManager &operator=(DeviceManager const &) = delete;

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