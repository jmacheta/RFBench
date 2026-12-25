// The rfb command line's tests: the built rfb binary as a child process — `devices` through popen, `serve` through
// posix_spawn (CreateProcessW on Windows), a WebSocket client and plain HTTP against it, each on a port the system picks, so that the tests run
// next to each other and to anything else.

#include <gtest/gtest.h>

#include "rfbench/test_support/posix.hpp"
#ifdef _WIN32
#include <windows.h>
#define popen _popen
#define pclose _pclose
#define WIFEXITED(status) true
#define WEXITSTATUS(status) (status)
#else
#include <spawn.h>
#include <sys/wait.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "ws_client.hpp"

namespace {

// Every wait of a test ends here; rfb answers far inside it.
constexpr auto connect_limit = std::chrono::seconds(5);
constexpr auto exit_limit = std::chrono::seconds(2);

// The serve child: started, asked to end as Ctrl+C does, and asked whether it has ended.
class Child {
public:
  Child() = default;
  Child(Child const &) = delete;
  Child &operator=(Child const &) = delete;
  Child(Child &&) = delete;
  Child &operator=(Child &&) = delete;

#ifdef _WIN32
  // Quoted arguments are enough for the test's own: none holds a quote or ends in a backslash.
  bool start(std::vector<std::string> const &arguments) {
    std::string line;
    for(std::string const &argument : arguments) {
      line += "\"" + argument + "\" ";
    }
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION started{};
    if(CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &started) == FALSE) {
      return false;
    }
    CloseHandle(started.hThread);
    process = started.hProcess;
    group = started.dwProcessId;
    return true;
  }
  [[nodiscard]] bool interrupt() const { return GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, group) != FALSE; }
  // The exit code once the child has ended.
  [[nodiscard]] std::optional<int> exit_code() {
    DWORD code = 0;
    if(process == nullptr || WaitForSingleObject(process, 0) != WAIT_OBJECT_0 || GetExitCodeProcess(process, &code) == FALSE) {
      return std::nullopt;
    }
    CloseHandle(std::exchange(process, nullptr));
    return static_cast<int>(code);
  }
  ~Child() {
    if(process != nullptr) {
      TerminateProcess(process, 1);
      WaitForSingleObject(process, INFINITE);
      CloseHandle(process);
    }
  }

private:
  HANDLE process = nullptr;
  DWORD group = 0;
#else
  bool start(std::vector<std::string> arguments) {
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for(std::string &argument : arguments) {
      argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    return posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) == 0;
  }
  [[nodiscard]] bool interrupt() const { return kill(pid, SIGINT) == 0; }
  // The exit code once the child has ended; -1 for an end by a signal.
  [[nodiscard]] std::optional<int> exit_code() {
    int status = 0;
    if(pid <= 0 || waitpid(pid, &status, WNOHANG) != pid) {
      return std::nullopt;
    }
    pid = -1; // reaped: the destructor must not signal a reused pid
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  ~Child() {
    if(pid > 0) {
      kill(pid, SIGKILL);
      waitpid(pid, nullptr, 0);
    }
  }

private:
  pid_t pid = -1;
#endif
};

// A fixture over the rfb binary: a temporary web UI directory with an index.html, and the serve child process.
class Rfb : public ::testing::Test {
protected:
  void SetUp() override {
#ifdef _WIN32
    AllocConsole(); // console events reach a child only through a console; it fails harmlessly when there is one
#endif
    webui = std::filesystem::temp_directory_path() / ("rfbench_ut_rfb_" + std::to_string(static_cast<long>(getpid())));
    std::filesystem::remove_all(webui); // an ended test with the same process id may have left its log, which names its port
    std::filesystem::create_directories(webui);
    std::ofstream index{webui / "index.html"};
    index << "<html><body>rfbench ut rfb</body></html>\n";
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(webui, ignored); // a child still running keeps its log file open: Windows leaves it
  }

  /**
   * Starts rfb serve on a free port with the fixture's web UI directory, and waits for the line
   * that names the port; the line and what follows go to log_file().
   *
   * @param extra the options that follow, e.g. {"--log-level", "debug"}
   *
   * @return the port it listens on, 0 when it never said so (the test has then failed)
   */
  std::uint16_t spawn_serve(std::vector<std::string> const &extra = {});

  [[nodiscard]] std::filesystem::path log_file() const { return webui / "rfb.log"; }

  // Polls until the serve child ended or the exit limit passed; a shutdown regression fails the test instead of hanging it.
  std::optional<int> child_ended() {
    auto const begin = std::chrono::steady_clock::now();
    while(std::chrono::steady_clock::now() - begin < exit_limit) {
      if(auto const code = child.exit_code(); code.has_value()) {
        return code;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return std::nullopt;
  }

  Child child;
  std::filesystem::path webui;
};

// The rfb this file runs searches no network, whatever starts the tests.
[[maybe_unused]] bool const discovery_off = []() noexcept {
#ifdef _WIN32
  return _putenv_s("RFBENCH_DISCOVERY", "off") == 0;
#else
  return setenv("RFBENCH_DISCOVERY", "off", 1) == 0; // NOLINT(concurrency-mt-unsafe,misc-include-cleaner): before any thread
#endif
}();

// The rfb binary as the shell names it: cmd.exe reads a leading "/" as a switch.
std::string native_rfb() {
  std::filesystem::path binary{RFBENCH_RFB};
  binary.make_preferred();
  return binary.string();
}

/**
 * Runs the rfb binary with a command line and collects what it wrote, stdout and stderr together.
 *
 * @param arguments the command line after "rfb"
 *
 * @return the exit code and the output, in `output`
 */
int run_rfb(std::string const &arguments, std::string &output) {
  // NOLINTNEXTLINE(misc-const-correctness): the Windows branch below changes it
  std::string command = "\"" + native_rfb() + "\" " + arguments + " 2>&1";
#ifdef _WIN32
  command = "call " + command; // cmd.exe strips the outer quotes of a line that starts with one
#endif
  // NOLINTNEXTLINE(cert-env33-c): the test runs the built rfb binary on a fixed command line and collects its output
  FILE *const pipe = popen(command.c_str(), "r");
  if(pipe == nullptr) {
    output = "popen failed";
    return -1;
  }
  std::array<char, 1024> line{};
  while(fgets(line.data(), line.size(), pipe) != nullptr) {
    output += line.data();
  }
  int const status = pclose(pipe);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/**
 * Waits until a file holds a line that contains a text, or the deadline passes.
 *
 * @param file the file to read
 * @param text what a line must hold
 * @param end when to give up
 *
 * @return the file's content
 */
std::string wait_for_line(std::filesystem::path const &file, std::string const &text, std::chrono::steady_clock::time_point end) {
  for(;;) {
    std::ifstream const input{file};
    std::ostringstream held;
    held << input.rdbuf();
    if(held.str().find(text) != std::string::npos || std::chrono::steady_clock::now() >= end) {
      return held.str();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

std::uint16_t Rfb::spawn_serve(std::vector<std::string> const &extra) {
  std::vector<std::string> arguments{RFBENCH_RFB, "serve", "--port", "0", "--webui", webui.string(), "--log-file", log_file().string()};
  arguments.insert(arguments.end(), extra.begin(), extra.end());
  EXPECT_TRUE(child.start(arguments));
  std::string const listening = "listening on 127.0.0.1:";
  // The comma ends the port: only a whole line has it, never one still being written.
  std::string const held = wait_for_line(log_file(), ", web UI ", std::chrono::steady_clock::now() + connect_limit);
  auto const found = held.find(listening);
  if(found == std::string::npos) {
    ADD_FAILURE() << "rfb serve did not say it listens:\n" << held;
    return 0;
  }
  return static_cast<std::uint16_t>(std::stoul(held.substr(found + listening.size())));
}

TEST_F(Rfb, RfbDevicesListsTheSimDevice) {
  // Both paths are quoted so that a build tree with a space in it still runs.
  // NOLINTNEXTLINE(misc-const-correctness): the Windows branch below changes it
  std::string command = "\"" + native_rfb() + "\" devices --plugins \"" + RFBENCH_UT_SERVER_PLUGINS + "\"";
#ifdef _WIN32
  command = "call " + command; // cmd.exe strips the outer quotes of a line that starts with one
#endif
  // NOLINTNEXTLINE(cert-env33-c): the test runs the built rfb binary on a fixed command line and collects its output
  FILE *const pipe = popen(command.c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  std::string output;
  std::array<char, 1024> line{};
  while(fgets(line.data(), line.size(), pipe) != nullptr) {
    output += line.data();
  }
  int const status = pclose(pipe);
  ASSERT_TRUE(WIFEXITED(status)) << output;
  EXPECT_EQ(WEXITSTATUS(status), 0) << output;

  // Other modules in the directory may find real devices on the bench; only the sim entry is checked.
  bool found = false;
  std::istringstream stream{output};
  std::string row;
  while(std::getline(stream, row)) {
    found = found || row.starts_with("sim:analyzer");
  }
  EXPECT_TRUE(found) << output;
}

TEST_F(Rfb, RfbServeAnswersHelloAndServesTheWebUi) {
  std::uint16_t const port = spawn_serve();
  ASSERT_NE(port, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  client.send({{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 2}}}});
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_FALSE((*answer)["result"].value("client", std::string{}).empty());
  EXPECT_EQ((*answer)["result"].value("protocol", 0), 2);

  std::string body;
  EXPECT_EQ(http_get(port, "/", body), 200);
  EXPECT_NE(body.find("rfbench ut rfb"), std::string::npos) << body;
}

TEST_F(Rfb, RfbHelpListsEveryOption) {
  std::string serve_help;
  EXPECT_EQ(run_rfb("serve --help", serve_help), 0) << serve_help;
  for(char const *option : {"--port", "--bind", "--plugins", "--webui", "--address", "--log-level", "--log-file", "--help"}) {
    EXPECT_NE(serve_help.find(option), std::string::npos) << "serve --help misses " << option << ":\n" << serve_help;
  }
  // Every option's help line says its default.
  for(char const *text : {"(default: 8080)", "(default: 127.0.0.1)", "(default: webui/ next to the executable)",
                          "(default: plugins/ next to the executable)", "(default: info)", "(default: none)"}) {
    EXPECT_NE(serve_help.find(text), std::string::npos) << "serve --help misses the default " << text << ":\n" << serve_help;
  }
  std::string devices_help;
  EXPECT_EQ(run_rfb("devices --help", devices_help), 0) << devices_help;
  for(char const *option : {"--plugins", "--address", "--log-level", "--log-file", "--help"}) {
    EXPECT_NE(devices_help.find(option), std::string::npos) << "devices --help misses " << option << ":\n" << devices_help;
  }
  for(char const *text : {"(default: plugins/ next to the executable)", "(default: info)", "(default: none)"}) {
    EXPECT_NE(devices_help.find(text), std::string::npos) << "devices --help misses the default " << text << ":\n" << devices_help;
  }
}

TEST_F(Rfb, RfbWithoutASubcommandEndsWithTheUsageAndTheCode) {
  std::string output;
  EXPECT_EQ(run_rfb("", output), 2) << output;
  EXPECT_NE(output.find("Usage: rfb"), std::string::npos) << output;
}

TEST_F(Rfb, RfbServeEndsWithTheErrorWhenThePortIsTaken) {
  // A socket of this test holds the port, so civetweb cannot listen on it (exit code 1).
  auto const sock = socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_GE(sock, 0);
  struct sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes struct sockaddr*; a sockaddr_in is not one
  ASSERT_EQ(bind(sock, reinterpret_cast<struct sockaddr *>(&address), sizeof(address)), 0);
  ASSERT_EQ(listen(sock, 1), 0);
  socklen_t length = sizeof(address);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes struct sockaddr*; a sockaddr_in is not one
  ASSERT_EQ(getsockname(sock, reinterpret_cast<struct sockaddr *>(&address), &length), 0);
  std::string const taken = std::to_string(ntohs(address.sin_port));

  std::string output;
  EXPECT_EQ(run_rfb("serve --port " + taken + " --webui " + webui.string(), output), 1) << output;
  EXPECT_NE(output.find("could not listen"), std::string::npos) << output;
  rfbench::test_support::close_socket(sock);
}

TEST_F(Rfb, RfbUnknownOptionEndsWithTheUsageAndTheCode) {
  std::string output;
  EXPECT_EQ(run_rfb("serve --bogus", output), 2) << output;
  EXPECT_NE(output.find("Unknown argument"), std::string::npos) << output;
  EXPECT_NE(output.find("Usage: rfb serve"), std::string::npos) << output;
  EXPECT_EQ(run_rfb("serve --log-level loud", output), 2) << output;
  EXPECT_NE(output.find("allowed options"), std::string::npos) << output;
  EXPECT_NE(output.find("Usage: rfb serve"), std::string::npos) << output;
}

TEST_F(Rfb, RfbVersionPrintsTheProjectVersion) {
  std::string output;
  EXPECT_EQ(run_rfb("--version", output), 0) << output;
  EXPECT_EQ(output, std::string{RFBENCH_VERSION} + "\n");
}

TEST_F(Rfb, RfbServeWritesItsStartLineToTheLogFile) {
  ASSERT_NE(spawn_serve({"--log-level", "info"}), 0); // the port is read from the start line
  auto const held = wait_for_line(log_file(), "plugins:", std::chrono::steady_clock::now() + connect_limit);
  EXPECT_NE(held.find("web UI " + webui.string()), std::string::npos) << held;
  EXPECT_NE(held.find("plugins:"), std::string::npos) << held;

  ASSERT_TRUE(child.interrupt());
  auto const ended = child_ended();
  ASSERT_TRUE(ended.has_value()) << "the serve child did not end within the exit limit";
  EXPECT_EQ(ended.value(), 0);
}

TEST_F(Rfb, RfbDebugLevelLogsARequest) {
  std::uint16_t const port = spawn_serve({"--log-level", "debug"});
  ASSERT_NE(port, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));
  client.send({{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 2}}}});
  ASSERT_TRUE(client.wait_answer(1).has_value());

  ASSERT_TRUE(child.interrupt());
  auto const ended = child_ended();
  ASSERT_TRUE(ended.has_value()) << "the serve child did not end within the exit limit";
  EXPECT_EQ(ended.value(), 0);

  std::ifstream const input{log_file()};
  std::ostringstream held;
  held << input.rdbuf();
  // Every line is "<time> <level> [logger] <message>"; the message is what the test compares.
  std::vector<std::string> messages;
  std::istringstream lines{held.str()};
  std::string line;
  while(std::getline(lines, line)) {
    auto const text = line.find("] ");
    if(text != std::string::npos) {
      messages.push_back(line.substr(text + 2));
    }
  }
  EXPECT_TRUE(std::ranges::find(messages, std::string{"c1 hello 1"}) != messages.end()) << held.str();
  EXPECT_TRUE(std::ranges::any_of(messages, [](std::string const &message) { return message.starts_with("c1 hello 1 ok "); })) << held.str();
}

TEST_F(Rfb, RfbServeEndsWithin2SecondsOnSigint) {
  std::uint16_t const port = spawn_serve();
  ASSERT_NE(port, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  ASSERT_TRUE(child.interrupt());
  auto const ended = child_ended();
  ASSERT_TRUE(ended.has_value()) << "the serve child did not end within the exit limit";
  EXPECT_EQ(ended.value(), 0);
}

} // namespace
