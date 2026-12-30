#ifndef RFBENCH_TRANSPORT_PROCESS_HPP
#define RFBENCH_TRANSPORT_PROCESS_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

/**
 * One end of a two-way byte channel between a program and the child it started, reachable by these two only: a socket
 * pair on Linux, a pipe on Windows. One thread may read while another writes.
 */
class Channel {
public:
  /**
   * Takes the end this process was given by ChildProcess::start_with_channel.
   *
   * @param argument the last argument of the command line
   *
   * @return the channel, or why the argument names none
   */
  [[nodiscard]] static Result<Channel> inherited(std::string_view argument);

  Channel(Channel &&other) noexcept;
  Channel &operator=(Channel &&other) noexcept;
  Channel(Channel const &) = delete;
  Channel &operator=(Channel const &) = delete;
  ~Channel();

  /**
   * Reads what has arrived, waiting for the first byte.
   *
   * @param buffer where the bytes go
   * @param timeout how long to wait for the first byte
   *
   * @return the count, 0 on a timeout; Status::disconnected when the other end is gone
   */
  [[nodiscard]] Result<std::size_t> read_some(std::span<char> buffer, std::chrono::milliseconds timeout) RFBENCH_PRE(!buffer.empty());

  /**
   * Writes all of the bytes.
   *
   * @param data the bytes
   * @param timeout how long the other end may take to accept more; milliseconds::max() waits for ever
   *
   * @return nothing, or why they could not be written (the channel is then unusable)
   */
  [[nodiscard]] Result<void> write_all(std::string_view data, std::chrono::milliseconds timeout);

private:
  friend class ChildProcess;
  explicit Channel(std::intptr_t handle) noexcept : handle{handle} {}

  std::intptr_t handle; // the descriptor or HANDLE, -1 once moved from
};

struct Spawned;

/**
 * A program that this one runs (the plugin host). It is stopped when the object goes, and it ends with this process,
 * also when this process is killed.
 */
class ChildProcess {
public:
  /**
   * Starts a program with a channel to it: the program gets the channel's other end, named by one more argument, inherits
   * this process's standard output and error and no other descriptor or handle.
   *
   * @param program the executable
   * @param arguments the arguments after the program's name, before the channel's
   *
   * @return the running program and this end of the channel, or why it cannot be started
   */
  [[nodiscard]] static Result<Spawned> start_with_channel(std::filesystem::path const &program, std::vector<std::string> arguments)
      RFBENCH_PRE(!program.empty());

  ChildProcess(ChildProcess &&other) noexcept;
  ChildProcess &operator=(ChildProcess &&other) noexcept;
  ChildProcess(ChildProcess const &) = delete;
  ChildProcess &operator=(ChildProcess const &) = delete;

  /** Stops the program. */
  ~ChildProcess();

  /**
   * Tells whether the program still runs.
   *
   * @return false once it has ended
   */
  [[nodiscard]] bool is_running();

  /**
   * Waits for the program to end.
   *
   * @param limit how long to wait at most
   *
   * @return true once it has ended
   */
  [[nodiscard]] bool wait(std::chrono::milliseconds limit);

  /**
   * @return "exit code N" or "signal N" once is_running() or wait() has seen the end, else ""
   */
  [[nodiscard]] std::string const &how_it_ended() const { return ending; }

  /**
   * Asks the program to end (SIGTERM; on Windows CTRL_BREAK_EVENT) and kills it when it has not ended within the grace time; it does nothing once it
   * has ended.
   *
   * @param grace how long the program may take to end
   */
  void stop(std::chrono::milliseconds grace = std::chrono::seconds{3}) RFBENCH_PRE(grace >= std::chrono::milliseconds{0});

private:
#ifdef _WIN32
  ChildProcess(int pid, void *process, void *job) noexcept;

  int pid;       // 0 once the program has ended
  void *process; // its HANDLE and its job's, nullptr once it has ended
  void *job;
#else
  explicit ChildProcess(int pid) noexcept;

  int pid; // 0 once the program has ended and was reaped
#endif
  std::string ending;
};

struct Spawned {
  ChildProcess process;
  Channel channel;
};

} // namespace rfbench::transport

#endif
