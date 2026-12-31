#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>
#ifndef _WIN32
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <termios.h>

#include "posix_io.hpp"
#endif

#include "read_until.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/posix.hpp"
#include "rfbench/transport/announce.hpp"
#include "rfbench/transport/process.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/tcp_socket.hpp"
#include "rfbench/transport/udp_socket.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::transport::Status;

// The same reply for every read.
class ScriptedStream final : public rfbench::transport::Stream {
public:
  std::string written;

  rfbench::transport::Result<void> write(std::string_view data) override {
    written += data;
    return {};
  }
  rfbench::transport::Result<std::string> read_until(std::string_view delimiter, [[maybe_unused]] std::chrono::milliseconds timeout) override {
    if(replies.empty()) {
      return std::unexpected{rfbench::transport::Error{.status = Status::timeout, .message = "nothing"}};
    }
    std::string reply = replies.front();
    replies.erase(replies.begin());
    EXPECT_TRUE(reply.ends_with(delimiter));
    return reply;
  }
  void discard_input() override { ++discarded; }

  std::vector<std::string> replies;
  int discarded = 0;
};

[[nodiscard]] std::filesystem::path temporary(std::string const &name) {
  auto const folder = std::filesystem::temp_directory_path() / ("rfbench_ut_transport_" + std::to_string(getpid()));
  std::filesystem::create_directories(folder);
  return folder / name;
}

} // namespace

#ifndef _WIN32
TEST(Udp, ASocketThatFailsIsNotTheSameAsSilence) {
  int const unused = ::open("/dev/null", O_RDWR); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
  ASSERT_GE(unused, 0);
  ::close(unused);
  auto socket = rfbench::transport::UdpSocket::open(0x7F000001, 0); // takes the number just freed
  ASSERT_TRUE(socket.has_value());
  auto const silent = socket->receive(1ms);
  ASSERT_TRUE(silent.has_value());
  EXPECT_FALSE(silent->has_value());
  int const other = ::open("/dev/null", O_RDWR); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
  ASSERT_GE(other, 0);
  ASSERT_EQ(::dup2(other, unused), unused); // no socket any more: it polls as readable and recvfrom fails
  ::close(other);
  EXPECT_FALSE(socket->receive(1s).has_value());
}
#endif

TEST(Recording, ReplaysWhatWasRecorded) {
  auto const file = temporary("round_trip.jsonl");
  auto inner = std::make_unique<ScriptedStream>();
  inner->replies = {"version\r\ntinySA4_v1.4\r\nch> ", std::string{"\xFF\x00garbage\r\nch> ", 15}};
  {
    auto recorder = rfbench::transport::record(std::move(inner), file);
    ASSERT_TRUE(recorder.has_value());
    ASSERT_TRUE((*recorder)->write("version\r").has_value());
    ASSERT_TRUE((*recorder)->read_until("ch> ", 1s).has_value());
    ASSERT_TRUE((*recorder)->write("\r").has_value());
    ASSERT_TRUE((*recorder)->read_until("ch> ", 1s).has_value());
    EXPECT_EQ((*recorder)->read_until("ch> ", 1ms).error().status, Status::timeout); // leaves no line
  }
  std::ifstream input{file};
  std::string line;
  std::getline(input, line);
  EXPECT_EQ(line, "{\"rfbench_serial_recording\":1}");
  std::getline(input, line);
  EXPECT_NE(line.find("\"dir\":\"tx\",\"data\":\"version\\r\""), std::string::npos) << line;
  int lines = 2;
  while(std::getline(input, line)) {
    ++lines;
  }
  EXPECT_EQ(lines, 5);
  auto const replayed = rfbench::transport::replay(file);
  ASSERT_TRUE(replayed.has_value());
  ASSERT_TRUE((*replayed)->write("version\r").has_value());
  EXPECT_EQ((*replayed)->read_until("ch> ", 1s).value(), "version\r\ntinySA4_v1.4\r\nch> ");
  ASSERT_TRUE((*replayed)->write("\r").has_value());
  EXPECT_EQ((*replayed)->read_until("ch> ", 1s).value(), std::string("\xFF\x00garbage\r\nch> ", 15)); // bytes that are no UTF-8
}

TEST(Recording, DiscardInputReachesTheStreamAndWritesNoLine) {
  // The recording passes it on and writes no line for it.
  auto const file = temporary("discard.jsonl");
  auto inner = std::make_unique<ScriptedStream>();
  ScriptedStream const *const wrapped = inner.get();
  {
    auto recorder = rfbench::transport::record(std::move(inner), file);
    ASSERT_TRUE(recorder.has_value());
    (*recorder)->discard_input();
    EXPECT_EQ(wrapped->discarded, 1);
  }
  std::ifstream input{file};
  std::string line;
  int lines = 0;
  while(std::getline(input, line)) {
    ++lines;
  }
  EXPECT_EQ(lines, 1); // the header only
}

TEST(Recording, ARecordingRefusesAFileItCannotCreate) {
  auto const file = temporary("no_such_folder/round.jsonl");
  auto const refused = rfbench::transport::record(std::make_unique<ScriptedStream>(), file);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().message, "cannot write the recording " + file.string());
}

TEST(Recording, AMemberOfAnotherTypeIsAnErrorWithItsLine) {
  auto const file = temporary("types.jsonl");
  std::ofstream{file} << "{\"rfbench_serial_recording\":1}\n{\"dir\":1}\n";
  auto const wrong_dir = rfbench::transport::replay(file);
  ASSERT_FALSE(wrong_dir.has_value());
  EXPECT_NE(wrong_dir.error().message.find("line 2"), std::string::npos) << wrong_dir.error().message;
  std::ofstream{file} << "{\"rfbench_serial_recording\":\"one\"}\n";
  EXPECT_FALSE(rfbench::transport::replay(file).has_value());
}

#ifndef _WIN32
TEST(Recording, AFileThatCannotBeWrittenFailsOneWrite) {
  auto const file = temporary("full.jsonl");
  auto recorder = rfbench::transport::record(std::make_unique<ScriptedStream>(), file);
  ASSERT_TRUE(recorder.has_value());
  rlimit before{};
  ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &before), 0);
  auto const previous = std::signal(SIGXFSZ, SIG_IGN);
  rlimit const full{.rlim_cur = std::filesystem::file_size(file), .rlim_max = before.rlim_max};
  ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &full), 0);
  auto const first = (*recorder)->write("version\r");
  auto const second = (*recorder)->write("version\r");
  EXPECT_EQ(::setrlimit(RLIMIT_FSIZE, &before), 0);
  static_cast<void>(std::signal(SIGXFSZ, previous));
  EXPECT_FALSE(first.has_value());
  EXPECT_TRUE(second.has_value()) << "one error, the device goes on";
}
#endif

TEST(Recording, ReplayRefusesWhatTheRecordingLacks) {
  auto const file = temporary("mismatch.jsonl");
  std::ofstream{file} << "{\"rfbench_serial_recording\":1}\n"
                         "{\"t\":0.0,\"dir\":\"tx\",\"data\":\"version\\r\"}\n"
                         "{\"t\":0.1,\"dir\":\"rx\",\"data\":\"v1\\r\\nch> \"}\n";
  auto replayed = rfbench::transport::replay(file);
  ASSERT_TRUE(replayed.has_value());
  auto const different = (*replayed)->write("info\r");
  ASSERT_FALSE(different.has_value());
  EXPECT_EQ(different.error().status, Status::failed);
  EXPECT_EQ(different.error().message, "replay line 2: the driver sent \"info\\r\", the recording has \"version\\r\"");
  EXPECT_EQ((*replayed)->read_until("ch> ", 1ms).error().status, Status::timeout); // a read before the write has no reply
  ASSERT_TRUE((*replayed)->write("version\r").has_value());
  EXPECT_EQ((*replayed)->read_until("> ", 1s)->size(), 8U);
  EXPECT_FALSE((*replayed)->write("version\r").has_value()) << "the recording ended";
  EXPECT_EQ((*replayed)->read_until("ch> ", 1ms).error().status, Status::timeout);
}

namespace {

[[nodiscard]] std::function<void(std::string)> collector(std::vector<std::string> &lines) {
  return [&lines](std::string line) { lines.push_back(std::move(line)); };
}

} // namespace

TEST(Tracing, ReportsEveryWriteAndReadWithTheTimeSinceTheWrite) {
  auto inner = std::make_unique<ScriptedStream>();
  ScriptedStream const *const seen = inner.get();
  inner->replies = {"version\r\n"};
  std::vector<std::string> lines;
  auto traced_stream = rfbench::transport::traced(std::move(inner), collector(lines));
  ASSERT_TRUE(traced_stream->write("version\r").has_value());
  ASSERT_TRUE(traced_stream->read_until("\n", 1s).has_value());
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(lines[0], "> version\\r");
  EXPECT_TRUE(lines[1].starts_with("< version\\r\\n (+")) << lines[1];
  EXPECT_TRUE(lines[1].ends_with(" ms)")) << lines[1];
  EXPECT_EQ(seen->written, "version\r") << "the bytes pass through unchanged";
}

TEST(Tracing, ShowsBinaryAsItsLengthAndFirstBytes) {
  auto inner = std::make_unique<ScriptedStream>();
  std::string const binary = std::string("\xFF\x00", 2) + "garbage\r\n0123456789"; // 21 bytes: past the 16 shown
  std::vector<std::string> lines;
  auto traced_stream = rfbench::transport::traced(std::move(inner), collector(lines));
  ASSERT_TRUE(traced_stream->write(binary).has_value());
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(lines[0], "> 21 bytes: ff 00 67 61 72 62 61 67 65 0d 0a 30 31 32 33 34") << lines[0];
}

TEST(Tracing, CutsALineAtTwoHundredCharacters) {
  auto inner = std::make_unique<ScriptedStream>();
  std::string const long_text(300, 'x');
  std::vector<std::string> lines;
  auto traced_stream = rfbench::transport::traced(std::move(inner), collector(lines));
  ASSERT_TRUE(traced_stream->write(long_text).has_value());
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(lines[0].size(), 202U) << "199 characters and the ellipsis, which takes three bytes";
  EXPECT_EQ(lines[0].substr(0, 3), "> x");
  EXPECT_EQ(lines[0].substr(199), "\xE2\x80\xA6");
}

TEST(Tracing, ReportsNothingForACallThatFailed) {
  auto inner = std::make_unique<ScriptedStream>(); // no reply: every read times out
  std::vector<std::string> lines;
  auto traced_stream = rfbench::transport::traced(std::move(inner), collector(lines));
  EXPECT_EQ(traced_stream->read_until("ch> ", 1ms).error().status, Status::timeout);
  EXPECT_TRUE(lines.empty());
}

TEST(Recording, ReplayChecksTheDelimiterAndTheFile) {
  auto const file = temporary("delimiter.jsonl");
  std::ofstream{file} << "{\"rfbench_serial_recording\":1}\n{\"dir\":\"rx\",\"data\":\"abc\"}\n";
  auto replayed = rfbench::transport::replay(file);
  EXPECT_EQ((*replayed)->read_until("ch> ", 1ms).error().status, Status::failed);
  EXPECT_FALSE(rfbench::transport::replay(temporary("missing.jsonl")).has_value());
  std::ofstream{file} << "";
  EXPECT_FALSE(rfbench::transport::replay(file).has_value());
  std::ofstream{file} << "{\"other\":1}\n";
  EXPECT_FALSE(rfbench::transport::replay(file).has_value());
  std::ofstream{file} << "{\"rfbench_serial_recording\":1}\n{\"dir\":\"up\",\"data\":\"\"}\n";
  EXPECT_FALSE(rfbench::transport::replay(file).has_value());
}

// The serial port and the USB lists are tried on Linux only.
#ifndef _WIN32
namespace {

// Its slave is what a SerialPort opens.
struct Terminal {
  int master = ::posix_openpt(O_RDWR | O_NOCTTY);
  std::string slave;

  Terminal() {
    EXPECT_GE(master, 0);
    EXPECT_EQ(::grantpt(master), 0);
    EXPECT_EQ(::unlockpt(master), 0);
    // NOLINTNEXTLINE(concurrency-mt-unsafe): ptsname is the POSIX interface; this test owns the terminal and no other thread calls it
    slave = ::ptsname(master);
  }
  Terminal(Terminal const &) = delete;
  Terminal &operator=(Terminal const &) = delete;
  Terminal(Terminal &&) = delete;
  Terminal &operator=(Terminal &&) = delete;
  ~Terminal() { ::close(master); }

  void send(std::string_view data) const { EXPECT_EQ(::write(master, data.data(), data.size()), static_cast<ssize_t>(data.size())); }
};

} // namespace

TEST(SerialPort, WritesReadsUntilADelimiterAndKeepsTheRest) {
  Terminal const terminal;
  auto port = rfbench::transport::SerialPort::open(terminal.slave);
  ASSERT_TRUE(port.has_value());
  ASSERT_TRUE(port->write("hello\r").has_value());
  std::string typed(6, '\0');
  EXPECT_EQ(::read(terminal.master, typed.data(), typed.size()), 6);
  EXPECT_EQ(typed, "hello\r") << "raw mode: no echo, no translation";
  terminal.send("one\r\nch> two\r\nch");
  EXPECT_EQ(port->read_until("ch> ", 1s).value(), "one\r\nch> ");
  auto const early = port->read_until("ch> ", 20ms);
  ASSERT_FALSE(early.has_value());
  EXPECT_EQ(early.error().status, Status::timeout);
  terminal.send("> ");
  EXPECT_EQ(port->read_until("ch> ", 1s).value(), "two\r\nch> ") << "bytes before a timeout are kept, and a delimiter may arrive in pieces";
  terminal.send("stale");
  std::this_thread::sleep_for(20ms);
  port->discard_input();
  EXPECT_EQ(port->read_until("x", 10ms).error().status, Status::timeout);
  EXPECT_EQ(port->read_until("x", 10ms).error().message, "no 1-byte delimiter in time");
}

TEST(SerialPort, IsExclusiveAndRefusesWhatItCannotOpen) {
  Terminal const terminal;
  auto const first = rfbench::transport::SerialPort::open(terminal.slave);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(rfbench::transport::SerialPort::open(terminal.slave).error().status, Status::in_use);
  EXPECT_EQ(rfbench::transport::SerialPort::open("/dev/null/none").error().status, Status::failed);
}

TEST(SerialPort, RefusesAPortThatAnotherProgramLocked) {
  Terminal const terminal;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): open's signature is variadic; without O_CREAT no mode follows the flags
  int const other = ::open(terminal.slave.c_str(), O_RDWR | O_NOCTTY);
  ASSERT_GE(other, 0);
  ASSERT_EQ(::flock(other, LOCK_EX | LOCK_NB), 0); // a program that ignores the exclusive-open flag, as flock users do
  EXPECT_EQ(rfbench::transport::SerialPort::open(terminal.slave).error().status, Status::in_use);
  ::close(other);
}

TEST(SerialPort, RestoresTheSettingsItFoundWhenItCloses) {
  Terminal const terminal;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg): open's signature is variadic; the port's settings are those of the terminal, whoever opens it
  int const other = ::open(terminal.slave.c_str(), O_RDWR | O_NOCTTY);
  ASSERT_GE(other, 0);
  termios before{};
  ASSERT_EQ(::tcgetattr(other, &before), 0);
  before.c_lflag |= ECHO | ICANON;
  ASSERT_EQ(::tcsetattr(other, TCSANOW, &before), 0);
  {
    auto const port = rfbench::transport::SerialPort::open(terminal.slave);
    ASSERT_TRUE(port.has_value());
    termios during{};
    ASSERT_EQ(::tcgetattr(other, &during), 0);
    EXPECT_EQ(during.c_lflag & static_cast<tcflag_t>(ECHO | ICANON), 0U) << "raw mode while open";
  }
  termios after{};
  ASSERT_EQ(::tcgetattr(other, &after), 0);
  EXPECT_EQ(after.c_lflag, before.c_lflag);
  EXPECT_EQ(after.c_iflag, before.c_iflag);
  EXPECT_EQ(after.c_oflag, before.c_oflag);
  EXPECT_EQ(after.c_cflag, before.c_cflag);
  ::close(other);
}

namespace {

/** A handler without SA_RESTART makes a blocked poll fail with EINTR. */
void ignore_signal([[maybe_unused]] int signal_number) {}

} // namespace

TEST(SerialPort, ASignalDoesNotShortenAWait) {
  Terminal const terminal;
  auto port = rfbench::transport::SerialPort::open(terminal.slave);
  ASSERT_TRUE(port.has_value());
  struct sigaction action{};
  action.sa_handler = ignore_signal;
  ::sigemptyset(&action.sa_mask);
  struct sigaction previous{};
  ASSERT_EQ(::sigaction(SIGUSR1, &action, &previous), 0);
  pthread_t const waiting = ::pthread_self();
  std::thread interrupter{[&] {
    for(int signal = 0; signal < 5; ++signal) {
      std::this_thread::sleep_for(30ms);
      ::pthread_kill(waiting, SIGUSR1);
    }
  }};
  auto const started = std::chrono::steady_clock::now();
  auto const result = port->read_until("x", 300ms);
  auto const waited = std::chrono::steady_clock::now() - started;
  interrupter.join();
  ASSERT_EQ(::sigaction(SIGUSR1, &previous, nullptr), 0);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, Status::timeout);
  EXPECT_GE(waited, 290ms);
}

TEST(PosixErrors, ALinkTheNetworkLostIsDisconnectedOnAnOpenConnectionOnly) {
  for(int const code : {ETIMEDOUT, ENOTCONN, EHOSTUNREACH, ENETUNREACH, ENETDOWN, ECONNABORTED}) {
    errno = code;
    EXPECT_EQ(rfbench::transport::posix::connection_error("read").error().status, Status::disconnected) << code;
    errno = code;
    EXPECT_EQ(rfbench::transport::posix::system_error("connect").error().status, Status::failed) << code;
  }
}

TEST(SerialPort, ReportsAPortThatIsGone) {
  auto terminal = std::make_unique<Terminal>();
  auto port = rfbench::transport::SerialPort::open(terminal->slave);
  ASSERT_TRUE(port.has_value());
  terminal.reset();
  EXPECT_EQ(port->read_until("ch> ", 1s).error().status, Status::disconnected);
}

TEST(UsbSerial, ListsOnlyUsbSerialPortsWithTheirIds) {
  namespace fs = std::filesystem;
  auto const root = temporary("sysfs");
  fs::remove_all(root);
  auto const device = root / "devices" / "usb1" / "1-2";
  fs::create_directories(device / "1-2:1.0");
  fs::create_directories(root / "devices" / "platform" / "serial8250");
  fs::create_directories(root / "class" / "tty" / "ttyACM1");
  fs::create_directories(root / "class" / "tty" / "ttyS0");
  fs::create_directory_symlink(device / "1-2:1.0", root / "class" / "tty" / "ttyACM1" / "device");
  fs::create_directory_symlink(root / "devices" / "platform" / "serial8250", root / "class" / "tty" / "ttyS0" / "device");
  std::ofstream{device / "idVendor"} << "0483\n";
  std::ofstream{device / "idProduct"} << "5740\n";
  std::ofstream{device / "serial"} << "400\n";
  std::ofstream{device / "product"} << "tinySA4\n";
  auto const ports = rfbench::transport::list_usb_serial_ports(root / "class" / "tty");
  ASSERT_EQ(ports.size(), 1U);
  EXPECT_EQ(ports[0].path, "/dev/ttyACM1");
  EXPECT_EQ(ports[0].usb.vendor_id, 0x0483);
  EXPECT_EQ(ports[0].usb.product_id, 0x5740);
  EXPECT_EQ(ports[0].usb.serial, "400");
  EXPECT_EQ(ports[0].usb.product, "tinySA4");
  EXPECT_TRUE(rfbench::transport::list_usb_serial_ports(root / "nothing").empty());
}

TEST(UsbSerial, TellsDevicesThatShareAnIdPairByTheirProductName) {
  namespace fs = std::filesystem;
  auto const root = temporary("sysfs_products");
  fs::remove_all(root);
  fs::create_directories(root / "class" / "tty");
  int index = 1;
  for(std::string const product : {"tinySA4", "tinySA", "NanoVNA-H", ""}) { // Ultra, Basic, another device with ST's generic ID, none
    auto const device = root / "devices" / ("1-" + std::to_string(index));
    fs::create_directories(device / "1-1:1.0");
    fs::create_directories(root / "class" / "tty" / ("ttyACM" + std::to_string(index)));
    fs::create_directory_symlink(device / "1-1:1.0", root / "class" / "tty" / ("ttyACM" + std::to_string(index)) / "device");
    std::ofstream{device / "idVendor"} << "0483\n";
    std::ofstream{device / "idProduct"} << "5740\n";
    if(!product.empty()) {
      std::ofstream{device / "product"} << product << '\n';
    }
    ++index;
  }
  auto const ports = rfbench::transport::list_usb_serial_ports(root / "class" / "tty");
  ASSERT_EQ(ports.size(), 4U);
  EXPECT_TRUE(ports[0].matches(0x0483, 0x5740, "tinySA"));
  EXPECT_TRUE(ports[1].matches(0x0483, 0x5740, "tinySA"));
  EXPECT_FALSE(ports[2].matches(0x0483, 0x5740, "tinySA"));
  EXPECT_FALSE(ports[3].matches(0x0483, 0x5740, "tinySA"));
  EXPECT_FALSE(ports[0].matches(0x0483, 0x374b, "tinySA"));
}

#endif

namespace {

// Answers each line with the line in capitals, once.
class UpperServer {
public:
  UpperServer() : listener(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the socket interface takes struct sockaddr *, and sockaddr_in is its IPv4 form
    // NOLINTNEXTLINE(clang-analyzer-unix.StdCLibraryFunctions): a failed socket() would fail the bind below and the test with it; the analyzer cannot see that
    EXPECT_EQ(::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    EXPECT_EQ(::getsockname(listener, reinterpret_cast<sockaddr *>(&address), &size), 0);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    EXPECT_EQ(::listen(listener, 1), 0);
    port = ntohs(address.sin_port);
    thread = std::thread{[this] {
      auto const connection = ::accept(listener, nullptr, nullptr);
      if(connection == static_cast<rfbench::test_support::socket_t>(-1)) {
        return;
      }
      std::string line;
      char byte = 0;
      while(::recv(connection, &byte, 1, 0) == 1) {
        line += static_cast<char>(std::toupper(static_cast<unsigned char>(byte)));
        if(byte == '\n') {
          std::ignore = rfbench::test_support::send_text(connection, line);
          line.clear();
        }
      }
      rfbench::test_support::close_socket(connection);
    }};
  }
  UpperServer(UpperServer const &) = delete;
  UpperServer &operator=(UpperServer const &) = delete;
  UpperServer(UpperServer &&) = delete;
  UpperServer &operator=(UpperServer &&) = delete;
  ~UpperServer() {
    thread.join();
    rfbench::test_support::close_socket(listener);
  }

  std::uint16_t port = 0;

private:
  rfbench::test_support::socket_t listener;
  std::thread thread;
};

// An instrument with the event status register only.
[[nodiscard]] std::unique_ptr<rfbench::transport::Scpi>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two strings are the recording's file name and its lines; every caller names them
scpi_replay(std::string const &name, std::string const &lines, bool const &aborted,
            rfbench::transport::ScpiDialect dialect = {.errors = rfbench::transport::ScpiErrors::event_status, .timeout = 50ms}) {
  auto const file = temporary(name);
  std::ofstream{file} << "{\"rfbench_serial_recording\":1}\n" << lines;
  auto stream = rfbench::transport::replay(file);
  EXPECT_TRUE(stream.has_value());
  return std::make_unique<rfbench::transport::Scpi>(std::move(*stream), dialect, [&aborted] { return aborted; });
}

} // namespace

TEST(TcpSocket, ConnectsWritesReadsAndIsRecordedLikeAnyStream) {
  auto const file = temporary("tcp.jsonl");
  {
    UpperServer const server;
    auto socket = rfbench::transport::TcpSocket::connect("127.0.0.1", server.port, 1s);
    ASSERT_TRUE(socket.has_value()) << socket.error().message;
    auto recorder = rfbench::transport::record(std::make_unique<rfbench::transport::TcpSocket>(*std::move(socket)), file);
    ASSERT_TRUE(recorder.has_value());
    ASSERT_TRUE((*recorder)->write("*idn?\nsa:freq?\n").has_value());
    EXPECT_EQ((*recorder)->read_until("\n", 1s).value(), "*IDN?\n");
    EXPECT_EQ((*recorder)->read_until("\n", 1s).value(), "SA:FREQ?\n") << "the rest of a read stays for the next";
    EXPECT_EQ((*recorder)->read_until("\n", 10ms).error().status, Status::timeout);
  } // the server ends when the connection closes
  auto replayed = rfbench::transport::replay(file);
  ASSERT_TRUE(replayed.has_value());
  ASSERT_TRUE((*replayed)->write("*idn?\nsa:freq?\n").has_value());
  EXPECT_EQ((*replayed)->read_until("\n", 1s).value(), "*IDN?\n");
}

TEST(TcpSocket, ReportsAPortThatNobodyListensOnAndAHostThatIsNotThere) {
  std::uint16_t port = 0;
  {
    UpperServer const server;
    port = server.port;
    auto socket = rfbench::transport::TcpSocket::connect("127.0.0.1", port, 1s);
    ASSERT_TRUE(socket.has_value());
    rfbench::transport::TcpSocket closing = *std::move(socket);
    std::ignore = closing.write("x\n");
    EXPECT_EQ(closing.read_until("\n", 1s).value(), "X\n");
  }
  EXPECT_FALSE(rfbench::transport::TcpSocket::connect("127.0.0.1", port, 1s).has_value());
  EXPECT_FALSE(rfbench::transport::TcpSocket::connect("no.such.host.invalid", port, 1s).has_value());
}

#ifndef _WIN32
// A listener that accepts only what the test asks it to.
struct SilentServer {
  SilentServer() : listener(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the socket interface takes struct sockaddr *, and sockaddr_in is its IPv4 form
    // NOLINTNEXTLINE(clang-analyzer-unix.StdCLibraryFunctions): a failed socket() fails the bind and the test with it
    EXPECT_EQ(::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    EXPECT_EQ(::getsockname(listener, reinterpret_cast<sockaddr *>(&address), &size), 0);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    EXPECT_EQ(::listen(listener, 0), 0);
    port = ntohs(address.sin_port);
  }
  SilentServer(SilentServer const &) = delete;
  SilentServer &operator=(SilentServer const &) = delete;
  SilentServer(SilentServer &&) = delete;
  SilentServer &operator=(SilentServer &&) = delete;
  ~SilentServer() { rfbench::test_support::close_socket(listener); }

  [[nodiscard]] rfbench::transport::Result<rfbench::transport::TcpSocket> connect(std::chrono::milliseconds timeout) const {
    return rfbench::transport::TcpSocket::connect("127.0.0.1", port, timeout);
  }

  rfbench::test_support::socket_t listener;
  std::uint16_t port = 0;
};

TEST(TcpSocket, AConnectThatIsNotAnsweredTimesOut) {
  SilentServer const server;
  std::vector<rfbench::transport::TcpSocket> queued; // Linux drops the SYN once the accept queue is full
  for(int attempt = 0; attempt < 8; ++attempt) {
    auto socket = server.connect(200ms);
    if(!socket.has_value()) {
      EXPECT_EQ(socket.error().status, Status::timeout) << socket.error().message;
      return;
    }
    queued.push_back(*std::move(socket));
  }
  ADD_FAILURE() << "every connect was answered";
}

TEST(TcpSocket, AWriteToAPeerThatDoesNotReadTimesOut) {
  SilentServer const server;
  auto socket = server.connect(1s);
  ASSERT_TRUE(socket.has_value()) << socket.error().message;
  auto const written = socket->write(std::string(std::size_t{64} << 20U, 'x'));
  ASSERT_FALSE(written.has_value());
  EXPECT_EQ(written.error().status, Status::timeout) << written.error().message;
}

TEST(TcpSocket, APeerThatClosesInTheMiddleOfAReadDisconnects) {
  SilentServer const server;
  auto socket = server.connect(1s);
  ASSERT_TRUE(socket.has_value()) << socket.error().message;
  auto const connection = ::accept(server.listener, nullptr, nullptr);
  EXPECT_EQ(rfbench::test_support::send_text(connection, "half"), 4);
  rfbench::test_support::close_socket(connection);
  auto const reply = socket->read_until("\n", 1s);
  ASSERT_FALSE(reply.has_value());
  EXPECT_EQ(reply.error().status, Status::disconnected) << reply.error().message;
}
#endif

TEST(ReadUntil, GivesUpAtTheDeadlineWhileBytesKeepComing) {
  auto const begin = std::chrono::steady_clock::now();
  std::string pending;
  auto const reply = rfbench::transport::read_until(
      [&](std::span<char> buffer, std::chrono::milliseconds /*left*/) -> rfbench::transport::Result<std::size_t> {
        std::this_thread::sleep_for(1ms);
        buffer[0] = std::chrono::steady_clock::now() - begin < rfbench::test_support::latency(2s) ? 'x' : '\n';
        return 1;
      },
      pending, "\n", 50ms);
  ASSERT_FALSE(reply.has_value());
  EXPECT_EQ(reply.error().status, Status::timeout);
  EXPECT_FALSE(pending.empty()) << "what came stays for the next call";
}

TEST(Scpi, AnAbortEndsAQueryAtOnce) {
  bool const aborted = true;
  auto scpi = scpi_replay("scpi_abort.jsonl", R"({"dir":"tx","data":"*IDN?\n"}
)",
                          aborted);
  EXPECT_EQ(scpi->query("*IDN?").error().status, Status::aborted);
}

TEST(UdpSocket, ReceivesWhatItSendsToItselfCutAt512Bytes) {
  constexpr std::uint32_t loopback = 0x7F000001;
  auto socket = rfbench::transport::UdpSocket::open(loopback, 0);
  ASSERT_TRUE(socket.has_value()) << socket.error().message;
  ASSERT_TRUE(socket->send_to(std::string(600, 'x'), loopback, socket->port()));
  auto const datagram = socket->receive(rfbench::test_support::latency(1s));
  ASSERT_TRUE(datagram.has_value() && datagram->has_value());
  EXPECT_EQ((*datagram)->data, std::string(512, 'x'));
  EXPECT_EQ((*datagram)->port, socket->port());
}

TEST(Scpi, QueriesAndChecksEveryCommandAgainstTheEventStatus) {
  bool const aborted = false;
  auto scpi = scpi_replay("scpi_esr.jsonl",
                          R"({"dir":"tx","data":"*IDN?\n"}
{"dir":"rx","data":"Maker,Model,1,1.0\r\n"}
{"dir":"tx","data":"GEN:PORT 0\n"}
{"dir":"tx","data":"*ESR?\n"}
{"dir":"rx","data":"0\n"}
{"dir":"tx","data":"GEN:PORT 3\n"}
{"dir":"tx","data":"*ESR?\n"}
{"dir":"rx","data":"32\n"}
{"dir":"tx","data":"BOGUS?\n"}
{"dir":"tx","data":"*ESR?\n"}
{"dir":"rx","data":"32\n"}
{"dir":"tx","data":"SLOW?\n"}
{"dir":"tx","data":"*ESR?\n"}
{"dir":"rx","data":"0\n"}
)",
                          aborted);
  EXPECT_EQ(scpi->query("*IDN?").value(), "Maker,Model,1,1.0") << "without the terminator and a carriage return";
  EXPECT_TRUE(scpi->command("GEN:PORT 0").has_value());
  auto const refused = scpi->command("GEN:PORT 3");
  EXPECT_EQ(refused.error().status, Status::device);
  EXPECT_EQ(refused.error().message, "'GEN:PORT 3': the instrument reports a command error (event status 32)");
  EXPECT_EQ(scpi->query("BOGUS?").error().status, Status::device) << "a query without a reply that the instrument refused";
  auto const silent = scpi->query("SLOW?");
  EXPECT_EQ(silent.error().status, Status::timeout);
  EXPECT_EQ(silent.error().message, "no reply to 'SLOW?'");
}

TEST(Scpi, ReadsTheWholeErrorQueueAndReportsTheFirst) {
  bool const aborted = false;
  auto scpi = scpi_replay("scpi_queue.jsonl",
                          R"({"dir":"tx","data":"FREQ 1\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"-222,\"Data out of range\"\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"-113,\"Undefined header\"\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"+0,\"No error\"\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"0,\"No error\"\n"}
)",
                          aborted, {});
  auto const failed = scpi->command("FREQ 1");
  EXPECT_EQ(failed.error().status, Status::device);
  EXPECT_EQ(failed.error().message, R"('FREQ 1': the instrument reports -222,"Data out of range")");
  EXPECT_TRUE(scpi->check_errors().has_value());
}

TEST(Scpi, ALateReplyIsNoErrorAndTheNextQueryGetsItsOwn) {
  bool const aborted = false;
  // the first reply to TRACE? comes after SYST:ERR? was sent
  auto scpi = scpi_replay("scpi_late.jsonl",
                          R"({"dir":"tx","data":"TRACE?\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"-80.1,-79.2\n"}
{"dir":"rx","data":"0,\"No error\"\n"}
{"dir":"tx","data":"FREQ?\n"}
{"dir":"rx","data":"1000\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"-80.3,-79.4\n"}
{"dir":"rx","data":"-222,\"Data out of range\"\n"}
{"dir":"tx","data":"SYST:ERR?\n"}
{"dir":"rx","data":"0,\"No error\"\n"}
)",
                          aborted, {.timeout = 50ms});
  EXPECT_EQ(scpi->query("TRACE?").value_or("none"), "-80.1,-79.2");
  EXPECT_EQ(scpi->query("FREQ?").value_or("none"), "1000");
  auto const checked = scpi->check_errors();
  ASSERT_FALSE(checked.has_value());
  EXPECT_EQ(checked.error().message, R"(the instrument reports -222,"Data out of range")") << "the late line is skipped";
}

#ifndef _WIN32
TEST(UsbDevices, ListsTheDevicesWithTheirIdsAndSkipsInterfaces) {
  auto const root = temporary("usb_devices");
  std::filesystem::create_directories(root / "3-1.4");
  std::filesystem::create_directories(root / "3-1.4:1.0");
  std::ofstream{root / "3-1.4/idVendor"} << "1209\n";
  std::ofstream{root / "3-1.4/idProduct"} << "4121\n";
  std::ofstream{root / "3-1.4/serial"} << "209D30805532\n";
  std::ofstream{root / "3-1.4/product"} << "VNA\n";
  auto const devices = rfbench::transport::list_usb_devices(root);
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_EQ(devices[0].vendor_id, 0x1209);
  EXPECT_EQ(devices[0].product_id, 0x4121);
  EXPECT_EQ(devices[0].serial, "209D30805532");
  EXPECT_EQ(devices[0].product, "VNA");
  EXPECT_TRUE(rfbench::transport::list_usb_devices(root / "missing").empty());
}

TEST(ChildProcess, RunsAProgramAndStopsIt) {
  auto started = rfbench::transport::ChildProcess::start_with_channel("/bin/sleep", {"30"});
  ASSERT_TRUE(started.has_value());
  EXPECT_TRUE(started->process.is_running());
  auto const begin = std::chrono::steady_clock::now();
  started->process.stop();
  EXPECT_FALSE(started->process.is_running());
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(2s)) << "sleep ends on SIGTERM";
  EXPECT_FALSE(rfbench::transport::ChildProcess::start_with_channel("/nonexistent/program", {}).has_value());
}

TEST(ChildProcess, StopKillsAProgramThatIgnoresSigterm) {
  // sh traps SIGTERM away; stop() escalates to SIGKILL after the grace time and reaps the process.
  auto started = rfbench::transport::ChildProcess::start_with_channel("/bin/sh", {"-c", "trap '' TERM; echo >&3; while :; do sleep 0.1; done"});
  ASSERT_TRUE(started.has_value());
  std::array<char, 1> trapped{};
  ASSERT_TRUE(started->channel.read_some(trapped, rfbench::test_support::latency(5s)).has_value()); // before that SIGTERM ends it
  auto const begin = std::chrono::steady_clock::now();
  started->process.stop(200ms);
  EXPECT_FALSE(started->process.is_running());
  EXPECT_EQ(started->process.how_it_ended(), "signal 9");
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(2s)) << "the kill ends the program within the grace time";
}
#else
TEST(ChildProcess, RunsAProgramAndStopsIt) {
  auto started = rfbench::transport::ChildProcess::start_with_channel("C:\\windows\\system32\\cmd.exe", {"/c", "ping -n 30 127.0.0.1", "&", "rem"});
  ASSERT_TRUE(started.has_value()) << started.error().message;
  EXPECT_TRUE(started->process.is_running());
  auto const begin = std::chrono::steady_clock::now();
  started->process.stop(200ms);
  EXPECT_FALSE(started->process.is_running());
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(2s));
  EXPECT_FALSE(rfbench::transport::ChildProcess::start_with_channel("C:\\nonexistent\\program.exe", {}).has_value());
}
#endif

namespace {

TEST(Announce, ParsesExactlyWhatItEncodes) {
  using rfbench::transport::Announcement;
  using rfbench::transport::parse_announcement;
  Announcement const said{.instance = 0x0102030405060708, .port = 8080, .name = "lab-pc"};
  std::string const packet = rfbench::transport::encode_announcement(said);
  auto const heard = parse_announcement(packet);
  ASSERT_TRUE(heard.has_value());
  EXPECT_EQ(heard->instance, said.instance);
  EXPECT_EQ(heard->port, said.port);
  EXPECT_EQ(heard->name, said.name);

  auto const changed = [&packet](std::size_t offset, char byte) {
    std::string out = packet;
    out[offset] = byte;
    return out;
  };
  EXPECT_FALSE(parse_announcement("").has_value());
  EXPECT_FALSE(parse_announcement(packet.substr(0, packet.size() - 1)).has_value()) << "short";
  EXPECT_FALSE(parse_announcement(packet + 'x').has_value()) << "long";
  EXPECT_FALSE(parse_announcement(changed(0, 'X')).has_value()) << "magic";
  EXPECT_FALSE(parse_announcement(changed(4, 2)).has_value()) << "version";
  EXPECT_FALSE(parse_announcement(changed(16, ' ')).has_value()) << "a blank in the name";
  EXPECT_FALSE(parse_announcement(changed(16, '\x1b')).has_value()) << "an escape in the name";
  std::string no_port = changed(13, 0);
  no_port[14] = 0;
  EXPECT_FALSE(parse_announcement(no_port).has_value()) << "port 0";
  std::string const head = packet.substr(0, 15); // up to the name's length
  EXPECT_FALSE(parse_announcement(head + '\0').has_value()) << "no name";
  EXPECT_FALSE(parse_announcement(head + static_cast<char>(64) + std::string(64, 'a')).has_value()) << "a name too long";

  EXPECT_TRUE(rfbench::transport::is_discovery_query(rfbench::transport::discovery_query()));
  EXPECT_FALSE(rfbench::transport::is_discovery_query("RFBQ\x01")) << "shorter than an answer";
}

TEST(Announce, DiscoveryGoesToTheNetworkOrToALoopbackPortOnly) {
  using rfbench::transport::discovery_target;
  EXPECT_TRUE(discovery_target("lan")->lan);
  EXPECT_EQ(discovery_target("127.0.0.1:4000")->port, 4000);
  EXPECT_FALSE(discovery_target("127.0.0.1:4000")->lan);
  for(char const *const off : {"off", "", "192.168.1.1:4000", "127.0.0.1", "127.0.0.1:0", "127.0.0.1:x"}) {
    EXPECT_FALSE(discovery_target(off).has_value()) << off;
  }
  EXPECT_FALSE(discovery_target(nullptr).has_value());
}

} // namespace
