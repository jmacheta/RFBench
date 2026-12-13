// The rfb command line's tests (doc/plan.md P4c): the built rfb binary as a child process — `devices` through popen,
// `serve` through posix_spawn, a WebSocket client and plain HTTP against it, on port 18081.

#include <gtest/gtest.h>

#include <netinet/in.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <csignal>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include <nlohmann/json.hpp>

#include "ws_client.hpp"

namespace {

// The port the serve tests run rfb on; the tests run one after another and the teardown reaps the child.
constexpr std::uint16_t port = 18081;

// Every wait of a test ends here; rfb answers far inside it.
constexpr auto connect_limit = std::chrono::seconds(5);
constexpr auto exit_limit = std::chrono::seconds(2);

// A fixture over the rfb binary: a temporary web UI directory with an index.html, and the serve child process.
class Rfb : public ::testing::Test {
protected:
  void SetUp() override {
    webui = std::filesystem::temp_directory_path() / ("rfbench_ut_rfb_" + std::to_string(static_cast<long>(getpid())));
    std::filesystem::create_directories(webui);
    std::ofstream index{webui / "index.html"};
    index << "<html><body>rfbench ut rfb</body></html>\n";
  }

  void TearDown() override {
    if (pid > 0) {
      int status = 0;
      if (waitpid(pid, &status, WNOHANG) == 0) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
      }
      pid = -1;
    }
    std::error_code ignored;
    std::filesystem::remove_all(webui, ignored);
  }

  /**
   * Starts rfb serve on a port with the fixture's web UI directory and keeps the child's pid.
   *
   * @param serve_port the port to listen on
   * @param extra the options that follow, e.g. {"--log-level", "debug"}
   */
  void spawn_serve(std::uint16_t serve_port = port, std::vector<std::string> const &extra = {}) {
    std::string const rfb = RFBENCH_RFB;
    std::string const port_text = std::to_string(serve_port);
    std::string const webui_text = webui.string();
    std::vector<std::string> arguments{rfb, "serve", "--port", port_text, "--webui", webui_text};
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    std::vector<char *> argv;
    argv.reserve(arguments.size() + 1);
    for (std::string &argument : arguments) {
      argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    EXPECT_EQ(posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ), 0);
  }

  // Polls waitpid until the serve child ended or the exit limit passed; a shutdown regression fails the test instead of hanging it.
  bool child_ended(int &status) const {
    auto const begin = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - begin < exit_limit) {
      pid_t const done = waitpid(pid, &status, WNOHANG);
      if (done == pid) {
        return true;
      }
      if (done < 0) {
        return false; // waitpid failed; the test's expectations report it
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
  }

  pid_t pid = -1;
  std::filesystem::path webui;
};

/**
 * Runs the rfb binary with a command line and collects what it wrote, stdout and stderr together.
 *
 * @param arguments the command line after "rfb"
 *
 * @return the exit code and the output, in `output`
 */
int run_rfb(std::string const &arguments, std::string &output) {
  std::string const command = "\"" + std::string{RFBENCH_RFB} + "\" " + arguments + " 2>&1";
  // NOLINTNEXTLINE(cert-env33-c): the test runs the built rfb binary on a fixed command line and collects its output
  FILE *const pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) {
    output = "popen failed";
    return -1;
  }
  std::array<char, 1024> line{};
  while (fgets(line.data(), line.size(), pipe) != nullptr) {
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
std::string wait_for_line(std::filesystem::path const &file, std::string const &text,
                          std::chrono::steady_clock::time_point end) {
  for (;;) {
    const std::ifstream input{file};
    std::ostringstream held;
    held << input.rdbuf();
    if (held.str().find(text) != std::string::npos || std::chrono::steady_clock::now() >= end) {
      return held.str();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

TEST_F(Rfb, RfbDevicesListsTheSimDevice) {
  // Both paths are quoted so that a build tree with a space in it still runs.
  std::string const command =
      "\"" + std::string{RFBENCH_RFB} + "\" devices --plugins \"" + RFBENCH_UT_SERVER_PLUGINS + "\"";
  // NOLINTNEXTLINE(cert-env33-c): the test runs the built rfb binary on a fixed command line and collects its output
  FILE *const pipe = popen(command.c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  std::string output;
  std::array<char, 1024> line{};
  while (fgets(line.data(), line.size(), pipe) != nullptr) {
    output += line.data();
  }
  int const status = pclose(pipe);
  ASSERT_TRUE(WIFEXITED(status)) << output;
  EXPECT_EQ(WEXITSTATUS(status), 0) << output;

  // Other modules in the directory may find real devices on the bench; only the sim entry is checked.
  bool found = false;
  std::istringstream stream{output};
  std::string row;
  while (std::getline(stream, row)) {
    found = found || row.starts_with("sim:analyzer");
  }
  EXPECT_TRUE(found) << output;
}

TEST_F(Rfb, RfbServeAnswersHelloAndServesTheWebUi) {
  spawn_serve();
  ASSERT_GT(pid, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  client.send({{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 1}}}});
  auto const answer = client.wait_answer(1);
  ASSERT_TRUE(answer.has_value());
  ASSERT_TRUE(answer->contains("result")) << answer->dump();
  EXPECT_FALSE((*answer)["result"].value("client", std::string{}).empty());
  EXPECT_EQ((*answer)["result"].value("protocol", 0), 1);

  std::string body;
  EXPECT_EQ(http_get(port, "/", body), 200);
  EXPECT_NE(body.find("rfbench ut rfb"), std::string::npos) << body;
}

TEST_F(Rfb, RfbHelpListsEveryOption) {
  std::string serve_help;
  EXPECT_EQ(run_rfb("serve --help", serve_help), 0) << serve_help;
  for (char const *option : {"--port", "--bind", "--plugins", "--webui", "--address", "--log-level", "--log-file", "--help"}) {
    EXPECT_NE(serve_help.find(option), std::string::npos) << "serve --help misses " << option << ":\n" << serve_help;
  }
  // Every option's help line says its default (doc/server.md#command-line).
  for (char const *text : {"(default: 8080)", "(default: 127.0.0.1)", "(default: webui/ next to the executable)",
                           "(default: plugins/ next to the executable)", "(default: info)", "(default: none)"}) {
    EXPECT_NE(serve_help.find(text), std::string::npos) << "serve --help misses the default " << text << ":\n" << serve_help;
  }
  std::string devices_help;
  EXPECT_EQ(run_rfb("devices --help", devices_help), 0) << devices_help;
  for (char const *option : {"--plugins", "--address", "--log-level", "--log-file", "--help"}) {
    EXPECT_NE(devices_help.find(option), std::string::npos) << "devices --help misses " << option << ":\n" << devices_help;
  }
  for (char const *text : {"(default: plugins/ next to the executable)", "(default: info)", "(default: none)"}) {
    EXPECT_NE(devices_help.find(text), std::string::npos) << "devices --help misses the default " << text << ":\n" << devices_help;
  }
}

TEST_F(Rfb, RfbWithoutASubcommandEndsWithTheUsageAndTheCode) {
  std::string output;
  EXPECT_EQ(run_rfb("", output), 2) << output;
  EXPECT_NE(output.find("Usage: rfb"), std::string::npos) << output;
}

TEST_F(Rfb, RfbServeEndsWithTheErrorWhenThePortIsTaken) {
  // A socket of this test holds the port, so civetweb cannot listen on it (doc/server.md#command-line, exit code 1).
  int const sock = socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_GE(sock, 0);
  struct sockaddr_in address {};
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
  close(sock);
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
  auto const log_file = webui / "rfb.log";
  spawn_serve(18082, {"--log-level", "info", "--log-file", log_file.string()});
  ASSERT_GT(pid, 0);
  auto const held = wait_for_line(log_file, "listening on 127.0.0.1:18082",
                                  std::chrono::steady_clock::now() + connect_limit);
  EXPECT_NE(held.find("web UI " + webui.string()), std::string::npos) << held;
  EXPECT_NE(held.find("plugins:"), std::string::npos) << held;

  ASSERT_EQ(kill(pid, SIGINT), 0);
  int status = 0;
  auto const ended = child_ended(status);
  EXPECT_TRUE(ended) << "the serve child did not end within the exit limit";
  if (ended) {
    pid = -1; // reaped here; the teardown must not signal a reused pid
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
  }
}

TEST_F(Rfb, RfbDebugLevelLogsARequest) {
  auto const log_file = webui / "rfb-debug.log";
  spawn_serve(18083, {"--log-level", "debug", "--log-file", log_file.string()});
  ASSERT_GT(pid, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(18083, std::chrono::steady_clock::now() + connect_limit));
  client.send({{"id", 1}, {"method", "hello"}, {"params", {{"client", "test"}, {"protocol", 1}}}});
  ASSERT_TRUE(client.wait_answer(1).has_value());

  ASSERT_EQ(kill(pid, SIGINT), 0);
  int status = 0;
  auto const ended = child_ended(status);
  EXPECT_TRUE(ended) << "the serve child did not end within the exit limit";
  if (ended) {
    pid = -1; // reaped here; the teardown must not signal a reused pid
    EXPECT_TRUE(WIFEXITED(status));
  }

  const std::ifstream input{log_file};
  std::ostringstream held;
  held << input.rdbuf();
  // Every line is "<time> <level> [logger] <message>"; the message is what the test compares.
  std::vector<std::string> messages;
  std::istringstream lines{held.str()};
  std::string line;
  while (std::getline(lines, line)) {
    auto const text = line.find("] ");
    if (text != std::string::npos) {
      messages.push_back(line.substr(text + 2));
    }
  }
  EXPECT_TRUE(std::ranges::find(messages, std::string{"c1 hello 1"}) != messages.end()) << held.str();
  EXPECT_TRUE(std::ranges::any_of(messages, [](std::string const &message) { return message.starts_with("c1 hello 1 ok "); }))
      << held.str();
}

TEST_F(Rfb, RfbServeEndsWithin2SecondsOnSigint) {
  spawn_serve();
  ASSERT_GT(pid, 0);
  WsClient client;
  ASSERT_TRUE(client.connect(port, std::chrono::steady_clock::now() + connect_limit));

  ASSERT_EQ(kill(pid, SIGINT), 0);
  int status = 0;
  auto const ended = child_ended(status);
  EXPECT_TRUE(ended) << "the serve child did not end within the exit limit";
  if (ended) {
    pid = -1; // reaped here; the teardown must not signal a reused pid
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
  }
}

} // namespace