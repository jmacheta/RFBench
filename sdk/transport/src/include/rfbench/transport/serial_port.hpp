#ifndef RFBENCH_TRANSPORT_SERIAL_PORT_HPP
#define RFBENCH_TRANSPORT_SERIAL_PORT_HPP

#include <memory>
#include <string>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// A serial port in raw mode, 8 data bits, no parity, one stop bit, opened exclusively so that no other program can open it meanwhile.
class SerialPort final : public Stream {
public:
  /**
   * Opens a port.
   *
   * @param path the device file, e.g. /dev/ttyACM1
   * @param baud the baud rate: 9600 to 921600 in the usual steps
   *
   * @return the port, or why it cannot be used (Status::in_use when another program has it)
   */
  [[nodiscard]] static Result<SerialPort> open(std::string const &path, unsigned baud);

  SerialPort(SerialPort &&other) noexcept;
  SerialPort &operator=(SerialPort &&other) noexcept;
  ~SerialPort() override;

  [[nodiscard]] Result<void> write(std::string_view data) override;
  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override;
  [[nodiscard]] std::string_view waiting() const override;
  void discard_input() override;

private:
  struct Impl;
  explicit SerialPort(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::transport

#endif
