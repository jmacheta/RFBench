// The librevna plugin's pure functions, discovery and module (doc/plugins/librevna.md §1, §2, §5). The fake device the
// other unit tests use is scripted from the document, not recorded; no hardware is touched here.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/plugin.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;

// A packet the plugin can send, built the way its builders do.
Packet made_packet(PacketType type, std::vector<std::uint8_t> payload) { return Packet{.type = type, .payload = std::move(payload)}; }

std::vector<std::uint8_t> ascii(std::string_view text) { return {text.begin(), text.end()}; }

// The recordings of tests/data (made by the hardware tests), or nothing when they are not there yet.
std::vector<std::filesystem::path> recordings() {
  std::vector<std::filesystem::path> files;
  for (auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_LIBREVNA_DATA}) {
    if (entry.path().extension() == ".jsonl") {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files);
  return files;
}

// The packet types a recording holds: what the plugin sends and what the device answers with (librevna.md §2).
bool is_listed_for_replay(PacketType type) {
  switch (type) {
  case PacketType::RequestDeviceInfo:
  case PacketType::RequestDeviceStatus:
  case PacketType::SetIdle:
  case PacketType::SweepSettings:
  case PacketType::SpectrumAnalyzerSettings:
  case PacketType::Generator:
  case PacketType::Ack:
  case PacketType::Nack:
  case PacketType::DeviceInfo:
  case PacketType::DeviceStatus:
  case PacketType::VNADatapoint:
  case PacketType::SpectrumAnalyzerResult:
    return true;
  default:
    return false;
  }
}

// The wire bytes of one recording line's "hex" field.
std::vector<std::uint8_t> hex_bytes(std::string const &line) {
  auto const begin = line.find(R"("hex":")") + 7;
  auto const end = line.find('"', begin);
  std::string const hex = line.substr(begin, end - begin);
  std::vector<std::uint8_t> wire;
  for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
    wire.push_back(static_cast<std::uint8_t>(std::stoi(hex.substr(index, 2), nullptr, 16)));
  }
  return wire;
}

TEST(LibreVna, ALibreVnaLocatorParsesTheSerialForm) {
  auto const locator = parse_librevna_locator("209D30805532");
  ASSERT_TRUE(locator.has_value());
  EXPECT_EQ(locator->serial, "209D30805532");
}

TEST(LibreVna, ALibreVnaLocatorRefusesEveryFaultyPartAndNamesIt) {
  struct Case {
    std::string text;
    std::string names;
  };
  for (auto const &[text, names] : std::vector<Case>{{"", "serial"},
                                                     {"20 9D", "serial"},
                                                     {"209D-3080", "serial"},
                                                     {"host:19542", ":"},
                                                     {"a:b:c", ":"},
                                                     {":", "serial"}}) {
    auto const locator = parse_librevna_locator(text);
    ASSERT_FALSE(locator.has_value()) << text;
    EXPECT_EQ(locator.error().code, Code::invalid_argument) << text;
    EXPECT_NE(locator.error().message.find(names), std::string::npos) << text << ": " << locator.error().message;
  }
}

TEST(LibreVna, ACrcMatchesTheZlibCrc32) {
  // The check values of CRC-32/ISO-HDLC: the zlib `crc32` answers them, and the firmware's CRC32 (FW Protocol.cpp:15)
  // computes the same over header, length, type and payload (librevna.md §2).
  EXPECT_EQ(crc32({}), 0x00000000U);
  EXPECT_EQ(crc32(ascii("123456789")), 0xCBF43926U);
  auto const header = ascii(std::string_view{"\x5a\x08\x00\x07", 4}); // an empty SetIdle's bytes before its CRC
  EXPECT_EQ(crc32(header), 0x1583F4C1U);
}

TEST(LibreVna, APacketRoundTripsThroughEncodeAndDecode) {
  for (Packet const &packet : {made_packet(PacketType::Ack, {}),
                               made_packet(PacketType::SetIdle, {}),
                               made_packet(PacketType::RequestDeviceInfo, {}),
                               made_packet(PacketType::RequestDeviceStatus, {}),
                               made_packet(PacketType::Generator, build_generator(GeneratorSettings{.frequency = 433920000, .cdbm_level = -3000,
                                                                                                     .active_port = 2,
                                                                                                     .apply_amplitude_correction = true})),
                               made_packet(PacketType::SweepSettings, build_sweep_settings(SweepSettings{.f_start = 400000000, .f_stop = 500000000,
                                                                                                         .points = 101, .if_bandwidth = 10000,
                                                                                                         .cdbm_excitation_start = -3000,
                                                                                                         .cdbm_excitation_stop = -3000,
                                                                                                         .stages_word = 0x1240})),
                               made_packet(PacketType::VNADatapoint, std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})}) {
    auto const wire = encode_packet(packet.type, packet.payload);
    ASSERT_TRUE(wire.has_value()) << std::string{packet_name(packet.type)};
    // The length field carries the whole packet, header and checksum included.
    ASSERT_GE(wire->size(), 8U);
    EXPECT_EQ(wire->at(0), 0x5A);
    EXPECT_EQ(static_cast<unsigned>(wire->at(1)) | (static_cast<unsigned>(wire->at(2)) << 8U), wire->size());
    EXPECT_EQ(wire->at(3), static_cast<std::uint8_t>(packet.type));
    PacketDecoder decoder;
    decoder.feed(*wire);
    auto const decoded = decoder.next_packet();
    ASSERT_TRUE(decoded.has_value()) << std::string{packet_name(packet.type)};
    EXPECT_EQ(decoded->type, packet.type);
    EXPECT_EQ(decoded->payload, packet.payload);
    EXPECT_FALSE(decoder.next_packet().has_value());
  }
}

TEST(LibreVna, ADecodeFollowsTheFirmwareRules) {
  auto const encoded = encode_packet(PacketType::SetIdle, {});
  ASSERT_TRUE(encoded.has_value());
  auto const &wire = *encoded;
  // Garbage before the header is skipped.
  {
    PacketDecoder decoder;
    std::vector<std::uint8_t> stream{1, 2, 3};
    stream.insert(stream.end(), wire.begin(), wire.end());
    decoder.feed(stream);
    auto const packet = decoder.next_packet();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->type, PacketType::SetIdle);
  }
  // A length below 8 or above the bound skips one byte and resynchronises.
  {
    PacketDecoder decoder;
    std::vector<std::uint8_t> short_length{0x5A, 0x03, 0x00, 0x14, 0x00, 0x00, 0x00};
    decoder.feed(short_length);
    EXPECT_FALSE(decoder.next_packet().has_value());
    std::vector<std::uint8_t> stream{0x5A, 0xFF, 0xFF}; // a length above 1024: skipped as one byte of the scan
    stream.insert(stream.end(), wire.begin(), wire.end());
    decoder.feed(stream);
    auto const packet = decoder.next_packet();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->type, PacketType::SetIdle);
  }
  // A CRC mismatch drops one byte and resynchronises.
  {
    PacketDecoder decoder;
    std::vector<std::uint8_t> broken = wire;
    broken.at(broken.size() - 1) ^= 0xFFU;
    decoder.feed(broken);
    EXPECT_FALSE(decoder.next_packet().has_value());
    std::vector<std::uint8_t> stream;
    stream.insert(stream.end(), broken.begin(), broken.end());
    stream.insert(stream.end(), wire.begin(), wire.end());
    decoder.feed(stream);
    auto const packet = decoder.next_packet();
    ASSERT_TRUE(packet.has_value());
    EXPECT_EQ(packet->type, PacketType::SetIdle);
  }
  // A datapoint carries a zero CRC field: a nonzero one is refused, a zero one is accepted.
  {
    auto const encoded_point = encode_packet(PacketType::VNADatapoint, std::vector<std::uint8_t>(12, 0));
    ASSERT_TRUE(encoded_point.has_value());
    auto const &datapoint = *encoded_point;
    PacketDecoder decoder;
    decoder.feed(datapoint);
    ASSERT_TRUE(decoder.next_packet().has_value());
    auto wrong = datapoint;
    wrong.at(wrong.size() - 1) = 0x01; // the CRC field nonzero on a datapoint
    PacketDecoder other;
    other.feed(wrong);
    EXPECT_FALSE(other.next_packet().has_value());
  }
  // A partial packet stays buffered until the rest arrives.
  {
    PacketDecoder decoder;
    decoder.feed({wire.data(), wire.size() - 1});
    EXPECT_FALSE(decoder.next_packet().has_value());
    decoder.feed({wire.data() + wire.size() - 1, 1});
    EXPECT_TRUE(decoder.next_packet().has_value());
  }
}

// A DeviceInfo payload too short for the identity bytes is a device error, never a throw out of the plugin (device
// model §4.1); the replay path is the trust boundary that can carry one.
TEST(LibreVna, AShortDeviceInfoPayloadIsAnErrorNotAThrow) {
  std::vector<std::uint8_t> const payload{0x0E, 0x00, 0x01, 0x06, 0x05, 0x01}; // six bytes: the version and four of the five identity bytes
  auto const info = parse_device_info(payload);
  ASSERT_FALSE(info.has_value());
  EXPECT_EQ(info.error().code, Code::device_error);
}

// The never-send list of librevna.md §5 in every spelling: the type numbers the firmware lists (FW Protocol.hpp:573).
TEST(LibreVna, TheNeverSendListIsRefusedInEveryPacketType) {
  std::vector<PacketType> all;
  for (int number = 0; number <= 34; ++number) {
    if (number == 1) {
      continue; // no packet type carries the number 1 (FW Protocol.hpp:573)
    }
    all.push_back(static_cast<PacketType>(number));
  }
  std::vector<PacketType> forbidden{PacketType::ManualControl,          PacketType::FirmwarePacket,          PacketType::ClearFlash,
                                    PacketType::PerformFirmwareUpdate, PacketType::SourceCalPoint, PacketType::ReceiverCalPoint, PacketType::FrequencyCorrection};
  for (PacketType const type : all) {
    bool const should = std::ranges::contains(forbidden, type);
    EXPECT_EQ(is_never_sent(type), should) << std::string{packet_name(type)};
  }
}

// The scan: every packet the plugin can build passes the guard (librevna.md §5).
TEST(LibreVna, EveryPacketThePluginCanBuildPassesTheGuard) {
  SweepSettings sweep; // the builders with edge values
  sweep.f_start = 0;
  sweep.f_stop = 6000000000;
  sweep.points = 4501;
  sweep.if_bandwidth = 50000;
  sweep.cdbm_excitation_start = -4000;
  sweep.cdbm_excitation_stop = -4000;
  SpectrumAnalyzerSettings analyzer;
  analyzer.f_start = 0;
  analyzer.f_stop = 6000000000;
  analyzer.rbw = 111500;
  analyzer.points = 1001;
  analyzer.tracking_generator_port = 1;
  analyzer.tracking_power = 0;
  GeneratorSettings generator;
  generator.frequency = 6000000000;
  generator.cdbm_level = 0;
  generator.active_port = 2;
  for (Packet const &packet : {made_packet(PacketType::RequestDeviceInfo, {}),
                               made_packet(PacketType::RequestDeviceStatus, {}),
                               made_packet(PacketType::SetIdle, {}),
                               made_packet(PacketType::SweepSettings, build_sweep_settings(sweep)),
                               made_packet(PacketType::SpectrumAnalyzerSettings, build_spectrum_analyzer_settings(analyzer)),
                               made_packet(PacketType::Generator, build_generator(generator))}) {
    EXPECT_FALSE(is_never_sent(packet.type)) << std::string{packet_name(packet.type)};
    EXPECT_TRUE(encode_packet(packet.type, packet.payload).has_value());
  }
}

// Every packet of every recording decodes to the fields the document names, and none is on the never-send list.
TEST(LibreVna, ARecordedPacketDecodesToItsDocumentFields) {
  auto const files = recordings();
  if (files.empty()) {
    GTEST_SKIP() << "no recordings in tests/data yet: they are re-made by the bench run";
  }
  int packets = 0;
  for (auto const &file : files) {
    std::ifstream input{file};
    std::string line;
    while (std::getline(input, line)) {
      if (line.find(R"("dir":"rx")") == std::string::npos) {
        continue;
      }
      PacketDecoder decoder;
      decoder.feed(hex_bytes(line));
      auto const packet = decoder.next_packet();
      ASSERT_TRUE(packet.has_value()) << file << ": the rx line is no packet";
      switch (packet->type) {
      case PacketType::Ack:
      case PacketType::Nack:
        EXPECT_TRUE(packet->payload.empty()) << file << ": " << std::string{packet_name(packet->type)};
        break;
      case PacketType::DeviceInfo:
        EXPECT_TRUE(parse_device_info(packet->payload).has_value()) << file;
        break;
      case PacketType::DeviceStatus:
        EXPECT_TRUE(parse_device_status(packet->payload).has_value()) << file;
        break;
      case PacketType::VNADatapoint: {
        auto const point = parse_vna_datapoint(packet->payload);
        ASSERT_TRUE(point.has_value()) << file;
        EXPECT_EQ((packet->payload.size() - 12) % 9, 0U) << file;
        EXPECT_EQ(point->real.size(), point->imag.size());
        EXPECT_EQ(point->real.size(), point->descr.size());
        break;
      }
      case PacketType::SpectrumAnalyzerResult:
        EXPECT_TRUE(parse_spectrum_analyzer_result(packet->payload).has_value()) << file;
        break;
      default:
        EXPECT_TRUE(is_listed_for_replay(packet->type)) << file << ": " << std::string{packet_name(packet->type)};
        break;
      }
      EXPECT_FALSE(is_never_sent(packet->type)) << file << ": " << std::string{packet_name(packet->type)};
      ++packets;
    }
  }
  std::println("decoded {} recorded packets", packets);
}

TEST(LibreVna, NoLibreVnaRecordingContainsAnUnlistedPacket) {
  auto const files = recordings();
  if (files.empty()) {
    GTEST_SKIP() << "no recordings in tests/data yet: they are re-made by the bench run";
  }
  for (auto const &file : files) {
    std::ifstream input{file};
    std::string line;
    while (std::getline(input, line)) {
      if (line.find(R"("dir":"tx")") == std::string::npos) {
        continue;
      }
      // The tx line holds the wire bytes as hex; decode them and check the type against the guard and the list.
      PacketDecoder decoder;
      decoder.feed(hex_bytes(line));
      auto const packet = decoder.next_packet();
      ASSERT_TRUE(packet.has_value()) << file << ": the tx line is no packet";
      EXPECT_FALSE(is_never_sent(packet->type)) << file << ": " << std::string{packet_name(packet->type)};
      EXPECT_TRUE(is_listed_for_replay(packet->type)) << file << ": " << std::string{packet_name(packet->type)};
    }
  }
}

DiscoveryContext usb_context() {
  DiscoveryContext context;
  context.usb = {rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4121, .serial = "209D30805532", .product = "VNA", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4122, .serial = "CAL1", .product = "LibreCAL", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4121, .serial = "", .product = "VNA", .manufacturer = ""}};
  context.configured = {"librevna:209D30805532", "librevna:NOT-ON-THE-BUS", "librevna:bad:port", "sim:analyzer"};
  context.open = {"librevna:209D30805532"};
  return context;
}

TEST(LibreVna, ALibreVnaDiscoversUsbAndConfiguredAddresses) {
  LibreVnaDriver driver;
  auto const found = driver.discover(usb_context());
  // The LibreCAL is never listed, a device without a serial is not listed, and the configured addresses come only
  // through the bus match: one entry, in_use because the address is open (librevna.md §1).
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found.at(0).address, "librevna:209D30805532");
  EXPECT_EQ(found.at(0).label, "LibreVNA 209D30805532");
  EXPECT_EQ(found.at(0).serial, "209D30805532");
  EXPECT_TRUE(found.at(0).in_use);
}

TEST(LibreVna, ALibreVnaListsNoDeviceWithoutASerial) {
  DiscoveryContext context;
  context.usb = {rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4122, .serial = "CAL1", .product = "LibreCAL", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4121, .serial = "", .product = "VNA", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4123, .serial = "X", .product = "other", .manufacturer = ""}};
  LibreVnaDriver driver;
  EXPECT_TRUE(driver.discover(context).empty());
}

TEST(LibreVna, TheLibreVnaModuleLoads) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_LIBREVNA);
  ASSERT_TRUE(library.has_value());
  EXPECT_EQ(library.value()->driver().name(), "librevna");
  DiscoveryContext const context;
  EXPECT_TRUE(library.value()->driver().discover(context).empty());
}

} // namespace