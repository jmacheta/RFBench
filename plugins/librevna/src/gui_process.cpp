// LibreVNA-GUI as a child process: where it is installed, its private configuration folder, a free port, and the wait until its SCPI
// server answers (librevna.md §1, §2b).

#include "librevna_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::plugins::librevna {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view program_name = "LibreVNA-GUI";
constexpr std::string_view folder_prefix = "rfbench-librevna-";
constexpr std::chrono::milliseconds connect_attempt{100};
constexpr std::chrono::milliseconds stop_slice{50};
constexpr std::string_view loopback = "127.0.0.1";

// The GUI's private configuration (librevna.md §2b): no automatic connect, one port excited, and −40 dBm wherever the GUI starts at
// its defaults.
constexpr std::string_view configuration =
    "[General]\n"
    "Acquisition.alwaysExciteBothPorts=false\n"
    "Startup.ConnectToFirstDevice=false\n"
    "Startup.DefaultSweep.excitation=-40\n"
    "Startup.Generator.level=-40\n";

Error unsupported(std::string message) { return Error{.code = Code::unsupported, .message = "librevna: " + std::move(message), .id = ""}; }

// Makes the private folder with the GUI's configuration under `LibreVNA/LibreVNA-GUI.conf`.
Result<std::filesystem::path> make_private_folder() {
  std::error_code error;
  auto pattern = (std::filesystem::temp_directory_path(error) / (std::string{folder_prefix} + "XXXXXX")).string();
  if (error) {
    return std::unexpected{Error{.code = Code::io_error, .message = "librevna: no temporary folder: " + error.message(), .id = ""}};
  }
  if (::mkdtemp(pattern.data()) == nullptr) {
    return std::unexpected{Error{.code = Code::io_error, .message = "librevna: cannot make the private folder '" + pattern + "'", .id = ""}};
  }
  std::filesystem::path const folder{pattern};
  std::filesystem::create_directories(folder / "LibreVNA", error);
  std::ofstream file{folder / "LibreVNA" / "LibreVNA-GUI.conf"};
  file << configuration;
  file.close();
  if (error || !file) {
    remove_private_folder(folder);
    return std::unexpected{Error{.code = Code::io_error, .message = "librevna: cannot write the private configuration", .id = ""}};
  }
  return std::filesystem::path{folder};
}

// A port nobody listens on, found by binding port 0 on the loopback address.
Result<std::uint16_t> free_port() {
  int const descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
  if (descriptor < 0) {
    return std::unexpected{Error{.code = Code::io_error, .message = "librevna: cannot make a socket to find a free port", .id = ""}};
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof address;
  bool const found = ::bind(descriptor, reinterpret_cast<sockaddr *>(&address), length) == 0 && // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
                     ::getsockname(descriptor, reinterpret_cast<sockaddr *>(&address), &length) == 0; // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes sockaddr
  ::close(descriptor);
  if (!found) {
    return std::unexpected{Error{.code = Code::io_error, .message = "librevna: cannot find a free port", .id = ""}};
  }
  return ntohs(address.sin_port);
}

// Waits for `duration` in slices, checking for a stop.
bool stopped_during(Progress &progress, std::chrono::milliseconds duration) {
  auto const end = std::chrono::steady_clock::now() + duration;
  while (std::chrono::steady_clock::now() < end) {
    if (progress.stop_requested() != StopReason::none) {
      return true;
    }
    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(stop_slice, end - std::chrono::steady_clock::now()));
  }
  return progress.stop_requested() != StopReason::none;
}

} // namespace

std::vector<std::filesystem::path> default_gui_folders() {
  std::vector<std::filesystem::path> folders;
  if (char const *path = std::getenv("PATH"); path != nullptr) { // NOLINT(concurrency-mt-unsafe): read once per search, nobody writes the environment
    std::string_view rest{path};
    while (!rest.empty()) {
      auto const colon = rest.find(':');
      if (colon != 0) {
        folders.emplace_back(rest.substr(0, colon));
      }
      rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
    }
  }
  if (char const *home = std::getenv("HOME"); home != nullptr) { // NOLINT(concurrency-mt-unsafe): read once per search, nobody writes the environment
    folders.emplace_back(std::filesystem::path{home} / ".local" / "bin");
  }
  for (std::string_view const folder : {"/usr/local/bin", "/usr/bin", "/opt/LibreVNA-GUI"}) {
    folders.emplace_back(folder);
  }
  return folders;
}

Result<std::filesystem::path> find_gui(std::vector<std::filesystem::path> const &folders) {
  std::string searched;
  for (auto const &folder : folders) {
    auto candidate = folder / program_name;
    std::error_code error;
    if (std::filesystem::is_regular_file(candidate, error) && ::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
    searched += (searched.empty() ? "" : ", ") + folder.string();
  }
  return std::unexpected{unsupported("LibreVNA-GUI is not installed: it is in none of " + searched)};
}

void remove_private_folder(std::filesystem::path const &folder) {
  if (folder.empty() || !folder.filename().string().starts_with(folder_prefix)) {
    return; // never remove a folder this plugin did not make
  }
  std::error_code error;
  std::filesystem::remove_all(folder, error);
}

Result<PrivateGui> start_private_gui(std::filesystem::path const &program, std::string const &serial, Host &host, Progress &progress) {
  auto folder = make_private_folder();
  if (!folder.has_value()) {
    return std::unexpected{folder.error()};
  }
  auto const port = free_port();
  if (!port.has_value()) {
    remove_private_folder(folder.value());
    return std::unexpected{port.error()};
  }
  std::vector<std::string> const environment{"XDG_CONFIG_HOME=" + folder->string(), "XDG_DATA_HOME=" + folder->string(),
                                             "XDG_CACHE_HOME=" + folder->string(), "QT_QPA_PLATFORM=offscreen"};
  auto process = transport::ChildProcess::start(program, {"--no-gui", "--port", std::to_string(port.value()), "--device", serial}, environment);
  if (!process.has_value()) {
    remove_private_folder(folder.value());
    return std::unexpected{to_device_error(process.error())};
  }
  PrivateGui gui{.process = std::make_unique<transport::ChildProcess>(std::move(process.value())), .stream = nullptr, .folder = folder.value(), .port = port.value()};
  auto const began = std::chrono::steady_clock::now();
  auto fail = [&](Error error) -> Result<PrivateGui> {
    gui.process->stop(gui_stop_grace);
    remove_private_folder(gui.folder);
    return std::unexpected{std::move(error)};
  };
  while (true) {
    if (progress.stop_requested() != StopReason::none) {
      return fail(Error{.code = Code::cancelled, .message = "librevna: cancelled while LibreVNA-GUI started", .id = ""});
    }
    auto socket = transport::TcpSocket::connect(std::string{loopback}, port.value(), connect_attempt);
    if (socket.has_value()) {
      gui.stream = std::make_unique<transport::TcpSocket>(std::move(socket.value()));
      host.log(Level::info, "librevna: LibreVNA-GUI listens on port " + std::to_string(port.value()) + " after " +
                                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count()) + " ms");
      return gui;
    }
    if (!gui.process->is_running()) {
      return fail(device_error("the GUI ended before its SCPI server started"));
    }
    if (std::chrono::steady_clock::now() - began > gui_start_limit) {
      return fail(Error{.code = Code::timeout, .message = "librevna: LibreVNA-GUI's SCPI server did not start within 10 s", .id = ""});
    }
    if (stopped_during(progress, connect_attempt)) {
      return fail(Error{.code = Code::cancelled, .message = "librevna: cancelled while LibreVNA-GUI started", .id = ""});
    }
  }
} // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks): a false positive on the unique_ptr members of the PrivateGui returned from the loop above

} // namespace rfbench::plugins::librevna
