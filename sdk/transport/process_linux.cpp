// ChildProcess on Linux: fork and execve, with the parent-death signal so that the program ends with the thread that started it.
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "posix_io.hpp"
#include "rfbench/transport/process.hpp"

extern char **environ; // NOLINT(readability-redundant-declaration): POSIX declares it nowhere

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds wait_step{10};

} // namespace

ChildProcess::ChildProcess(int pid) noexcept : pid{pid} {}

ChildProcess::ChildProcess(ChildProcess &&other) noexcept : pid{std::exchange(other.pid, 0)} {}

ChildProcess &ChildProcess::operator=(ChildProcess &&other) noexcept {
  if(this != &other) {
    stop();
    pid = std::exchange(other.pid, 0);
  }
  return *this;
}

ChildProcess::~ChildProcess() { stop(); }

Result<ChildProcess> ChildProcess::start(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                                         std::vector<std::string> const &environment) {
  // everything the child needs is made before fork, which in a threaded program allows only async-signal-safe calls afterwards
  std::string const path = program.string();
  std::vector<std::string> variables = environment;
  for(char **entry = environ; *entry != nullptr; ++entry) {
    std::string_view const variable{*entry};
    std::string_view const name = variable.substr(0, variable.find('='));
    if(std::ranges::none_of(environment,
                            [&](std::string const &set) { return set.starts_with(name) && set.size() > name.size() && set[name.size()] == '='; })) {
      variables.emplace_back(variable);
    }
  }
  std::vector<char *> argv{const_cast<char *>(path.c_str())}; // NOLINT(cppcoreguidelines-pro-type-const-cast): execve's signature
  for(std::string const &argument : arguments) {
    argv.push_back(const_cast<char *>(argument.c_str())); // NOLINT(cppcoreguidelines-pro-type-const-cast): execve's signature
  }
  argv.push_back(nullptr);
  std::vector<char *> envp;
  for(std::string &variable : variables) {
    envp.push_back(variable.data());
  }
  envp.push_back(nullptr);
  int const null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
  if(null < 0) {
    return posix::system_error("open /dev/null");
  }
  pid_t const parent = ::getpid();
  pid_t const child = ::fork();
  if(child == 0) {
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
    if(::getppid() != parent) { // the parent ended before prctl
      ::_exit(127);
    }
    ::dup2(null, STDIN_FILENO);
    ::dup2(null, STDOUT_FILENO);
    ::dup2(null, STDERR_FILENO);
    ::execve(path.c_str(), argv.data(), envp.data());
    ::_exit(127);
  }
  ::close(null);
  if(child < 0) {
    return posix::system_error("start " + path);
  }
  return ChildProcess{child};
}

bool ChildProcess::is_running() {
  if(pid != 0 && ::waitpid(pid, nullptr, WNOHANG) == pid) {
    pid = 0;
  }
  return pid != 0;
}

void ChildProcess::stop(std::chrono::milliseconds grace) {
  if(!is_running()) {
    return;
  }
  ::kill(pid, SIGTERM);
  for(auto waited = std::chrono::milliseconds{0}; waited < grace && is_running(); waited += wait_step) {
    std::this_thread::sleep_for(wait_step);
  }
  if(is_running()) {
    ::kill(pid, SIGKILL);
    ::waitpid(pid, nullptr, 0);
    pid = 0;
  }
}

} // namespace rfbench::transport
