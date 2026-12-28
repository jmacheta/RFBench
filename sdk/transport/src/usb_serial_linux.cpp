// /sys/class/tty/<name>/device is the USB interface, and one of its parents is the USB device.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

#include "rfbench/transport/usb_serial.hpp"

namespace rfbench::transport {

namespace {

constexpr int max_levels = 4; // from the interface up to the device, with room for a hub's ports in between
constexpr int hex_base = 16;

/** Empty when the file is missing. */
[[nodiscard]] std::string read_attribute(std::filesystem::path const &file) {
  std::ifstream input{file};
  std::string line;
  std::getline(input, line);
  return line;
}

/** Four hexadecimal digits; 0 when the file is missing. */
[[nodiscard]] std::uint16_t read_id(std::filesystem::path const &file) {
  std::string const text = read_attribute(file);
  std::uint16_t value = 0;
  std::ignore = std::from_chars(text.data(), text.data() + text.size(), value, hex_base);
  return value;
}

} // namespace

std::vector<UsbSerialPort> list_usb_serial_ports(std::filesystem::path const &tty_class) {
  namespace fs = std::filesystem;
  std::vector<UsbSerialPort> ports;
  std::error_code ignored;    // an unreadable entry is skipped
  std::error_code walk_error; // a missing directory is no ports, and a failed step ends the walk
  for(fs::directory_iterator it{tty_class, walk_error}; !walk_error && it != fs::directory_iterator{}; it.increment(walk_error)) {
    fs::directory_entry const &entry = *it;
    std::string const name = entry.path().filename().string();
    if(!name.starts_with("ttyACM") && !name.starts_with("ttyUSB")) {
      continue;
    }
    fs::path device = fs::canonical(entry.path() / "device", ignored);
    for(int level = 0; level < max_levels && !device.empty() && !fs::exists(device / "idVendor", ignored); ++level) {
      device = device.parent_path();
    }
    if(!fs::exists(device / "idVendor", ignored)) {
      continue; // not a USB device
    }
    ports.push_back({.path = "/dev/" + name,
                     .vendor_id = read_id(device / "idVendor"),
                     .product_id = read_id(device / "idProduct"),
                     .serial = read_attribute(device / "serial"),
                     .product = read_attribute(device / "product"),
                     .manufacturer = read_attribute(device / "manufacturer")});
  }
  std::ranges::sort(ports, {}, &UsbSerialPort::path);
  return ports;
}

std::string usb_serial_path(std::string const &locator) {
  std::error_code failed;
  std::filesystem::path path{locator};
  // weakly_canonical leaves a link whose target is missing unresolved.
  if(std::filesystem::is_symlink(path, failed)) {
    auto const target = std::filesystem::read_symlink(path, failed);
    path = target.is_absolute() ? target : path.parent_path() / target;
  }
  auto const resolved = std::filesystem::weakly_canonical(path, failed);
  return failed ? std::string{} : resolved.string();
}

std::vector<UsbDevice> list_usb_devices(std::filesystem::path const &devices) {
  namespace fs = std::filesystem;
  std::vector<std::pair<std::string, UsbDevice>> found;
  std::error_code walk_error; // a missing directory is no devices, and a failed step ends the walk
  for(fs::directory_iterator it{devices, walk_error}; !walk_error && it != fs::directory_iterator{}; it.increment(walk_error)) {
    fs::path const &device = it->path();
    std::error_code ignored;
    if(!fs::exists(device / "idVendor", ignored)) {
      continue; // an interface, or a hub's port
    }
    found.emplace_back(device.filename().string(), UsbDevice{.vendor_id = read_id(device / "idVendor"),
                                                             .product_id = read_id(device / "idProduct"),
                                                             .serial = read_attribute(device / "serial"),
                                                             .product = read_attribute(device / "product"),
                                                             .manufacturer = read_attribute(device / "manufacturer")});
  }
  std::ranges::sort(found, {}, &std::pair<std::string, UsbDevice>::first);
  std::vector<UsbDevice> list;
  list.reserve(found.size());
  for(auto &[name, device] : found) {
    list.push_back(std::move(device));
  }
  return list;
}

} // namespace rfbench::transport
