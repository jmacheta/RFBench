// USB serial ports and USB devices from SetupAPI: a port's USB device is the nearest parent of its device node whose
// instance ID is USB\VID_vvvv&PID_pppp\serial.
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include <windows.h>
// windows.h comes first
#include <initguid.h>

#include <cfgmgr32.h>
#include <devguid.h>
#include <devpkey.h>
#include <setupapi.h>

#include "rfbench/transport/usb_serial.hpp"
#include "win32_io.hpp"

namespace rfbench::transport {

namespace {

constexpr int max_levels = 4; // from the port's node up to the device, with room for an interface node in between
constexpr int hex_base = 16;

std::string instance_id(DEVINST node) {
  std::array<wchar_t, MAX_DEVICE_ID_LEN + 1> text{};
  if(CM_Get_Device_IDW(node, text.data(), MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) {
    return {};
  }
  return win32::narrow(text.data());
}

std::string node_property(DEVINST node, DEVPROPKEY const &key) {
  std::array<wchar_t, 256> text{};
  ULONG size = sizeof(text) - sizeof(wchar_t);
  DEVPROPTYPE type = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the API takes bytes
  if(CM_Get_DevNode_PropertyW(node, &key, &type, reinterpret_cast<PBYTE>(text.data()), &size, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) {
    return {};
  }
  return win32::narrow(text.data());
}

std::uint16_t read_id(std::string const &id, std::string_view tag) {
  auto const at = id.find(tag);
  std::uint16_t value = 0;
  if(at != std::string::npos) {
    char const *const first = id.data() + at + tag.size();
    std::ignore = std::from_chars(first, id.data() + id.size(), value, hex_base);
  }
  return value;
}

// The device that an instance ID names, unless it names an interface of a composite device or no USB device at all.
std::optional<UsbDevice> usb_device(DEVINST node) {
  std::string id = instance_id(node);
  std::ranges::transform(id, id.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
  if(!id.starts_with("USB\\VID_") || id.find("&MI_") != std::string::npos) {
    return std::nullopt;
  }
  std::string const original = instance_id(node);
  std::string serial = original.substr(original.rfind('\\') + 1);
  if(serial.find('&') != std::string::npos) { // made up by Windows for a device without a serial number
    serial.clear();
  }
  return UsbDevice{.vendor_id = read_id(id, "VID_"),
                   .product_id = read_id(id, "PID_"),
                   .serial = serial,
                   .product = node_property(node, DEVPKEY_Device_BusReportedDeviceDesc),
                   .manufacturer = node_property(node, DEVPKEY_Device_Manufacturer)};
}

// Calls `visit` with every present device of a class or enumerator.
template <class Visit> void for_each_device(GUID const *device_class, wchar_t const *enumerator, DWORD flags, Visit const &visit) {
  HDEVINFO const set = SetupDiGetClassDevsW(device_class, enumerator, nullptr, flags | DIGCF_PRESENT);
  if(set == INVALID_HANDLE_VALUE) {
    return;
  }
  SP_DEVINFO_DATA info{};
  info.cbSize = sizeof(info);
  for(DWORD index = 0; SetupDiEnumDeviceInfo(set, index, &info) != FALSE; ++index) {
    visit(set, info);
  }
  SetupDiDestroyDeviceInfoList(set);
}

// The COM name the port driver gave the device, empty when it is no COM port.
std::string port_name(HDEVINFO set, SP_DEVINFO_DATA &info) {
  HKEY const key = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
  if(key == INVALID_HANDLE_VALUE) {
    return {};
  }
  std::array<wchar_t, 32> text{};
  DWORD size = sizeof(text) - sizeof(wchar_t);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the API takes bytes
  LSTATUS const read = RegQueryValueExW(key, L"PortName", nullptr, nullptr, reinterpret_cast<LPBYTE>(text.data()), &size);
  RegCloseKey(key);
  std::string const name = read == ERROR_SUCCESS ? win32::narrow(text.data()) : std::string{};
  return name.starts_with("COM") ? name : std::string{};
}

} // namespace

std::vector<UsbSerialPort> list_usb_serial_ports(std::filesystem::path const & /*tty_class*/) {
  std::vector<UsbSerialPort> ports;
  for_each_device(&GUID_DEVCLASS_PORTS, nullptr, 0, [&](HDEVINFO set, SP_DEVINFO_DATA &info) {
    std::string const name = port_name(set, info);
    if(name.empty()) {
      return;
    }
    DEVINST node = info.DevInst;
    std::optional<UsbDevice> device = usb_device(node);
    for(int level = 0; level < max_levels && !device.has_value() && CM_Get_Parent(&node, node, 0) == CR_SUCCESS; ++level) {
      device = usb_device(node);
    }
    if(!device.has_value()) {
      return; // not a USB device
    }
    ports.push_back({.path = name,
                     .vendor_id = device->vendor_id,
                     .product_id = device->product_id,
                     .serial = device->serial,
                     .product = device->product,
                     .manufacturer = device->manufacturer});
  });
  std::ranges::sort(ports, {}, &UsbSerialPort::path);
  return ports;
}

std::vector<UsbDevice> list_usb_devices(std::filesystem::path const & /*devices*/) {
  std::vector<std::pair<std::string, UsbDevice>> found;
  for_each_device(nullptr, L"USB", DIGCF_ALLCLASSES, [&](HDEVINFO, SP_DEVINFO_DATA &info) {
    if(std::optional<UsbDevice> device = usb_device(info.DevInst); device.has_value()) {
      found.emplace_back(instance_id(info.DevInst), std::move(*device));
    }
  });
  std::ranges::sort(found, {}, &std::pair<std::string, UsbDevice>::first);
  std::vector<UsbDevice> list;
  list.reserve(found.size());
  for(auto &[id, device] : found) {
    list.push_back(std::move(device));
  }
  return list;
}

} // namespace rfbench::transport
