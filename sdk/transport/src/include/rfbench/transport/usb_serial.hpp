#ifndef RFBENCH_TRANSPORT_USB_SERIAL_HPP
#define RFBENCH_TRANSPORT_USB_SERIAL_HPP

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace rfbench::transport {

// A serial port that is a USB device, as the system describes it; no port is opened to find it.
struct UsbSerialPort {
  std::string path; // the device file, e.g. /dev/ttyACM1 (Windows: COM3)
  std::uint16_t vendor_id;
  std::uint16_t product_id;
  std::string serial;
  std::string product;
  std::string manufacturer;

  /**
   * Tells whether the port is a device of a model: some vendors share one USB ID pair, so the product name tells them apart.
   *
   * @param wanted_vendor the USB vendor ID
   * @param wanted_product the USB product ID
   * @param product_prefix what the product name starts with
   *
   * @return true when all three fit
   */
  [[nodiscard]] bool matches(std::uint16_t wanted_vendor, std::uint16_t wanted_product, std::string_view product_prefix) const;
};

inline bool UsbSerialPort::matches(std::uint16_t wanted_vendor, std::uint16_t wanted_product, std::string_view product_prefix) const {
  return vendor_id == wanted_vendor && product_id == wanted_product && product.starts_with(product_prefix);
}

/**
 * Lists the USB serial ports: ttyACM and ttyUSB from sysfs, on Windows the COM ports of USB devices from SetupAPI.
 *
 * @param tty_class the directory of the tty class (not used on Windows)
 *
 * @return the ports, ordered by path
 */
[[nodiscard]] std::vector<UsbSerialPort> list_usb_serial_ports(std::filesystem::path const &tty_class = "/sys/class/tty");

/**
 * Gives the path under which list_usb_serial_ports lists a port.
 *
 * @param locator the port as a user names it, also a link to it such as /dev/serial/by-id/...
 *
 * @return the path with the links resolved; on Windows the name as it is, which is no file
 */
[[nodiscard]] std::string usb_serial_path(std::string const &locator);

// A USB device as the system describes it; no device is opened to find it.
struct UsbDevice {
  std::uint16_t vendor_id;
  std::uint16_t product_id;
  std::string serial;
  std::string product;
  std::string manufacturer;
};

/**
 * Lists the USB devices from sysfs, on Windows from SetupAPI.
 *
 * @param devices the directory of the USB devices (not used on Windows)
 *
 * @return the devices, ordered by their place on the bus
 */
[[nodiscard]] std::vector<UsbDevice> list_usb_devices(std::filesystem::path const &devices = "/sys/bus/usb/devices");

} // namespace rfbench::transport

#endif
