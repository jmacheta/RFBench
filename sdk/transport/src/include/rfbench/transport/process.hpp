#ifndef RFBENCH_TRANSPORT_PROCESS_HPP
#define RFBENCH_TRANSPORT_PROCESS_HPP

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// A program that a driver runs to reach its device (LibreVNA-GUI as a SCPI server). It is stopped when the object goes, and it ends with
// the thread that started it (on Windows: with the engine's process), also when the engine is killed.
class ChildProcess {
public:
  /**
   * Starts a program with its standard input and output on /dev/null (NUL).
   *
   * @param program the executable
   * @param arguments the arguments after the program's name
   * @param environment variables NAME=value set for it on top of the engine's own
   *
   * @return the running program, or why it cannot be started
   */
  [[nodiscard]] static Result<ChildProcess> start(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                                                  std::vector<std::string> const &environment);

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
   * Asks the program to end (SIGTERM; on Windows CTRL_BREAK_EVENT) and kills it when it has not ended within the grace time; it does nothing once it has ended.
   *
   * @param grace how long the program may take to end
   */
  void stop(std::chrono::milliseconds grace = std::chrono::seconds{3});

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
};

} // namespace rfbench::transport

#endif
