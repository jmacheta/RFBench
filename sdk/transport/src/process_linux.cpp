// ChildProcess and Channel on Linux: fork and execve with the parent-death signal, and a socket pair. The signal is tied to
// the thread that forks, so one thread that lives as long as the process forks every program.
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "posix_io.hpp"
#include "rfbench/transport/process.hpp"

// NOLINTBEGIN(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables): POSIX declares environ as a non-const global;
// that is the interface, and the program reads it only
extern char **environ;
// NOLINTEND(readability-redundant-declaration,cppcoreguidelines-avoid-non-const-global-variables)

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds wait_step{10};
// The exit status a shell reports when it cannot exec the program.
constexpr int exec_failed_status = 127;
// The descriptor the child finds its end of the channel at.
constexpr int channel_descriptor = 3;

// Runs `task` on the thread that forks. It is never joined: PR_SET_PDEATHSIG fires when this thread ends.
void on_spawner(std::function<void()> task) {
  struct Spawner {
    std::mutex mutex;
    std::condition_variable queued;
    std::deque<std::packaged_task<void()>> tasks;
  };
  static Spawner *const spawner = [] {
    auto *const created = new Spawner; // NOLINT(cppcoreguidelines-owning-memory): the thread uses it until the process ends
    std::thread([created] {
      while(true) {
        std::unique_lock lock{created->mutex};
        created->queued.wait(lock, [created] { return !created->tasks.empty(); });
        auto next = std::move(created->tasks.front());
        created->tasks.pop_front();
        lock.unlock();
        next();
      }
    }).detach();
    return created;
  }();
  std::packaged_task<void()> packaged{std::move(task)};
  auto done = packaged.get_future();
  {
    std::scoped_lock const lock{spawner->mutex};
    spawner->tasks.push_back(std::move(packaged));
  }
  spawner->queued.notify_one();
  done.get();
}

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

namespace {

// channel < 0: standard input, output and error on /dev/null; else the channel at descriptor 3 and the output inherited.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): arguments and environment are both string lists
Result<int> spawn(std::filesystem::path const &program, std::vector<std::string> const &arguments, std::vector<std::string> const &environment,
                  int channel) {
  // everything the child needs is made before fork, which in a threaded program allows only async-signal-safe calls afterwards
  std::string const path = program.string();
  std::vector<std::string> variables = environment;
  for(char *const *entry = environ; *entry != nullptr; ++entry) {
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
  envp.reserve(variables.size() + 1);
  for(std::string &variable : variables) {
    envp.push_back(variable.data());
  }
  envp.push_back(nullptr);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): open's signature is variadic; without O_CREAT no mode follows the flags
  int const null = ::open("/dev/null", O_RDWR | O_CLOEXEC);
  if(null < 0) {
    return posix::system_error("open /dev/null");
  }
  pid_t const parent = ::getpid();
  pid_t child = -1;
  int failure = 0;
  on_spawner([&] {
    child = ::fork();
    if(child == 0) {
      // a program with a channel may hang in a library that ignores SIGTERM, and nobody is left to insist
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): prctl's interface is variadic
      ::prctl(PR_SET_PDEATHSIG, channel < 0 ? SIGTERM : SIGKILL);
      if(::getppid() != parent) { // the parent ended before prctl
        ::_exit(exec_failed_status);
      }
      ::setpgid(0, 0); // a Ctrl+C in the terminal reaches the parent only, which then stops its programs
      sigset_t none;
      ::sigemptyset(&none);
      ::sigprocmask(SIG_SETMASK, &none, nullptr); // NOLINT(concurrency-mt-unsafe): the child has one thread
      ::dup2(null, STDIN_FILENO);
      if(channel < 0) {
        ::dup2(null, STDOUT_FILENO);
        ::dup2(null, STDERR_FILENO);
      } else {
        if(channel == channel_descriptor) {
          ::fcntl(channel, F_SETFD, 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): fcntl's interface is variadic
        } else {
          ::dup2(channel, channel_descriptor);
        }
        ::close_range(channel_descriptor + 1, ~0U, 0); // the parent's devices and sockets stay with the parent
      }
      ::execve(path.c_str(), argv.data(), envp.data());
      ::_exit(exec_failed_status);
    }
    failure = errno;
  });
  ::close(null);
  if(child < 0) {
    errno = failure;
    return posix::system_error("start " + path);
  }
  return child;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): arguments and environment are both string lists in the public signature; every caller names them
Result<ChildProcess> ChildProcess::start(std::filesystem::path const &program, std::vector<std::string> const &arguments,
                                         std::vector<std::string> const &environment) {
  auto const child = spawn(program, arguments, environment, -1);
  if(!child.has_value()) {
    return std::unexpected{child.error()};
  }
  return ChildProcess{*child};
}

Result<Spawned> ChildProcess::start_with_channel(std::filesystem::path const &program, std::vector<std::string> arguments) {
  std::array<int, 2> ends{};
  if(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()) != 0) {
    return posix::system_error("socketpair");
  }
  Channel mine{ends[0]};
  Channel const theirs{ends[1]}; // closed here once the child has it
  arguments.emplace_back(std::to_string(channel_descriptor));
  if(::access(program.c_str(), X_OK) != 0) { // the fork would succeed and only the exec would fail
    return posix::system_error("start " + program.string());
  }
  auto const child = spawn(program, arguments, {}, ends[1]);
  if(!child.has_value()) {
    return std::unexpected{child.error()};
  }
  return Spawned{.process = ChildProcess{*child}, .channel = std::move(mine)};
}

Result<Channel> Channel::inherited(std::string_view argument) {
  int descriptor = -1;
  auto const parsed = std::from_chars(argument.data(), argument.data() + argument.size(), descriptor);
  if(parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() ||
     ::fcntl(descriptor, F_SETFD, FD_CLOEXEC) != 0) { // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg): fcntl's interface is variadic
    return std::unexpected{Error{.status = Status::failed, .message = "no channel " + std::string{argument}}};
  }
  return Channel{descriptor};
}

Channel::Channel(Channel &&other) noexcept : handle{std::exchange(other.handle, -1)} {}

Channel &Channel::operator=(Channel &&other) noexcept {
  std::swap(handle, other.handle);
  return *this;
}

Channel::~Channel() {
  if(handle >= 0) {
    ::close(static_cast<int>(handle));
  }
}

// NOLINTNEXTLINE(readability-make-member-function-const): it moves bytes through the channel
Result<std::size_t> Channel::read_some(std::span<char> buffer, std::chrono::milliseconds timeout) {
  auto const ready = posix::wait_for(static_cast<int>(handle), POLLIN, timeout);
  if(!ready.has_value()) {
    return std::unexpected{ready.error()};
  }
  if(!*ready) {
    return 0;
  }
  ssize_t const count = ::recv(static_cast<int>(handle), buffer.data(), buffer.size(), MSG_DONTWAIT);
  if(count > 0) {
    return static_cast<std::size_t>(count);
  }
  if(count < 0 && (errno == EAGAIN || errno == EINTR)) {
    return 0;
  }
  return std::unexpected{Error{.status = Status::disconnected, .message = "the channel was closed"}};
}

// NOLINTNEXTLINE(readability-make-member-function-const): it moves bytes through the channel
Result<void> Channel::write_all(std::string_view data, std::chrono::milliseconds timeout) {
  while(!data.empty()) {
    ssize_t const count = ::send(static_cast<int>(handle), data.data(), data.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if(count >= 0) {
      data.remove_prefix(static_cast<std::size_t>(count));
      continue;
    }
    if(errno != EAGAIN && errno != EINTR) {
      return posix::system_error("write to the channel");
    }
    auto const ready = posix::wait_for(static_cast<int>(handle), POLLOUT, timeout);
    if(!ready.has_value()) {
      return std::unexpected{ready.error()};
    }
    if(!*ready) {
      return std::unexpected{Error{.status = Status::timeout, .message = "the other end does not read"}};
    }
  }
  return {};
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
