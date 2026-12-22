// The librevna plugin's pure functions, discovery and module. The fake device the other unit tests use is scripted from
// the document, not recorded; no hardware is touched here.

#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <libusb-1.0/libusb.h>

#include "link.hpp"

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

// The packet types a recording holds: what the plugin sends and what the device answers with.
bool is_listed_for_replay(PacketType type) {
  switch (type) {
  case PacketType::RequestDeviceInfo:
  case PacketType::RequestDeviceStatus:
  case PacketType::RequestSourceCal:
  case PacketType::RequestReceiverCal:
  case PacketType::RequestFrequencyCorrection:
  case PacketType::SetIdle:
  case PacketType::SweepSettings:
  case PacketType::SpectrumAnalyzerSettings:
  case PacketType::Generator:
  case PacketType::Reference:
  case PacketType::InitiateSweep:
  case PacketType::Ack:
  case PacketType::Nack:
  case PacketType::DeviceInfo:
  case PacketType::DeviceStatus:
  case PacketType::SourceCalPoint:
  case PacketType::ReceiverCalPoint:
  case PacketType::FrequencyCorrection:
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
  // computes the same over header, length, type and payload.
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

// A DeviceInfo payload too short for the identity bytes is a device error, never a throw out of the plugin; the replay
// path is the trust boundary that can carry one.
TEST(LibreVna, AShortDeviceInfoPayloadIsAnErrorNotAThrow) {
  std::vector<std::uint8_t> const payload{0x0E, 0x00, 0x01, 0x06, 0x05, 0x01}; // six bytes: the version and four of the five identity bytes
  auto const info = parse_device_info(payload);
  ASSERT_FALSE(info.has_value());
  EXPECT_EQ(info.error().code, Code::device_error);
}

// The never-send list in every spelling: the type numbers the firmware lists (FW Protocol.hpp:573).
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

// The scan: every packet the plugin can build passes the guard.
TEST(LibreVna, EveryPacketThePluginCanBuildPassesTheGuard) {
  SweepSettings sweep; // the builders with edge values
  sweep.f_start = 0;
  sweep.f_stop = 6000000000;
  sweep.points = 4501;
  sweep.if_bandwidth = 50000;
  sweep.cdbm_excitation_start = -4000;
  sweep.cdbm_excitation_stop = -4000;
  sweep.standby = true;
  sweep.log_sweep = true;
  sweep.suppress_peaks = false;
  sweep.fixed_power = false;
  sweep.dwell_time_us = 10239;
  SpectrumAnalyzerSettings analyzer;
  analyzer.f_start = 0;
  analyzer.f_stop = 6000000000;
  analyzer.rbw = 111500;
  analyzer.points = 4501;
  analyzer.signal_id = true;
  analyzer.use_dft = true;
  analyzer.apply_receiver_correction = false;
  analyzer.apply_source_correction = true;
  analyzer.tracking_generator_port = 1;
  analyzer.tracking_power = 0;
  GeneratorSettings generator;
  generator.frequency = 6000000000;
  generator.cdbm_level = 0;
  generator.active_port = 2;
  ReferenceSettings reference;
  reference.output_freq_hz = 100000000;
  reference.automatic_switch = true;
  reference.use_external_ref = true;
  for (Packet const &packet : {made_packet(PacketType::RequestDeviceInfo, {}),
                               made_packet(PacketType::RequestDeviceStatus, {}),
                               made_packet(PacketType::RequestSourceCal, {}),
                               made_packet(PacketType::RequestReceiverCal, {}),
                               made_packet(PacketType::RequestFrequencyCorrection, {}),
                               made_packet(PacketType::SetIdle, {}),
                               made_packet(PacketType::Reference, build_reference(reference)),
                               made_packet(PacketType::SweepSettings, build_sweep_settings(sweep)),
                               made_packet(PacketType::SpectrumAnalyzerSettings, build_spectrum_analyzer_settings(analyzer)),
                               made_packet(PacketType::Generator, build_generator(generator))}) {
    EXPECT_FALSE(is_never_sent(packet.type)) << std::string{packet_name(packet.type)};
    EXPECT_TRUE(encode_packet(packet.type, packet.payload).has_value());
  }
}

// The fields of the two settings packets, exactly as the firmware lays them out.
TEST(LibreVna, TheSettingsPacketsCarryTheirBits) {
  SweepSettings const sweep{.f_start = 1000000000,
                            .f_stop = 1000000000,
                            .points = 101,
                            .if_bandwidth = 10000,
                            .cdbm_excitation_start = -3000,
                            .cdbm_excitation_stop = -2000,
                            .standby = true,
                            .suppress_peaks = true,
                            .fixed_power = false,
                            .log_sweep = true,
                            .dwell_time_us = 500};
  auto const wire = build_sweep_settings(sweep);
  ASSERT_EQ(wire.size(), 31U);
  // The configuration byte (offset 24): standby 0x01, suppress peaks 0x04, fixed power off, log 0x10 (FW Protocol.hpp:161).
  EXPECT_EQ(wire.at(24), 0x15U);
  EXPECT_EQ(static_cast<std::uint16_t>(static_cast<unsigned>(wire.at(29)) | (static_cast<unsigned>(wire.at(30)) << 8U)), 500U);
  SpectrumAnalyzerSettings const analyzer{.f_start = 950000000,
                                          .f_stop = 1050000000,
                                          .rbw = 1000,
                                          .points = 1001,
                                          .signal_id = true,
                                          .use_dft = true,
                                          .apply_receiver_correction = true,
                                          .apply_source_correction = false,
                                          .tracking_generator_port = 0,
                                          .tracking_power = -2000};
  auto const sa_wire = build_spectrum_analyzer_settings(analyzer);
  ASSERT_EQ(sa_wire.size(), 34U);
  // The configuration word (offset 22): signal ID 0x04, DFT 0x40, ARC 0x80 (FW Protocol.hpp:475).
  EXPECT_EQ(static_cast<unsigned>(sa_wire.at(22)) | (static_cast<unsigned>(sa_wire.at(23)) << 8U), 0xC4U);
}

// The Reference packet (11, 5 bytes): the output frequency in Hz and the two input bits (FW Protocol.hpp:186).
TEST(LibreVna, AReferencePacketCarriesTheOutputFrequencyAndTheInputBits) {
  auto const wire = build_reference(ReferenceSettings{.output_freq_hz = 10000000, .automatic_switch = false, .use_external_ref = true});
  ASSERT_EQ(wire.size(), 5U);
  EXPECT_EQ(static_cast<std::uint32_t>(static_cast<unsigned>(wire.at(0))) | (static_cast<unsigned>(wire.at(1)) << 8U) |
                (static_cast<unsigned>(wire.at(2)) << 16U) | (static_cast<unsigned>(wire.at(3)) << 24U),
            10000000U);
  EXPECT_EQ(wire.at(4), 0x02U); // bit 1 the forced external reference (FW Protocol.hpp:189)
  EXPECT_EQ(build_reference(ReferenceSettings{.output_freq_hz = 0}).size(), 5U);
}

// One calibration point packet (18/19, 14 bytes): the count, the number, the frequency in 10 Hz steps and the two
// port corrections in 0.01 dB; the two trailing port fields hardware 1 never fills (FW Protocol.hpp:519, Cal.cpp:112).
TEST(LibreVna, ACalPointParsesToItsDocumentFields) {
  // total 1, number 0, frequency 100000000 (1 GHz in 10 Hz steps), port 1 +100 (1 dB), port 2 −50 (−0.5 dB),
  // then the two trailing zeros.
  std::vector<std::uint8_t> payload{1, 0, 0x00, 0xE1, 0xF5, 0x05, 0x64, 0x00, 0xCE, 0xFF, 0x00, 0x00, 0x00, 0x00};
  auto const point = parse_cal_point(payload);
  ASSERT_TRUE(point.has_value()) << point.error().message;
  EXPECT_EQ(point->total_points, 1);
  EXPECT_EQ(point->point_num, 0);
  EXPECT_EQ(point->freq_lsb10hz, 100000000U);
  EXPECT_EQ(point->port1_dbm100, 100);
  EXPECT_EQ(point->port2_dbm100, -50);
  auto const short_payload = parse_cal_point({payload.begin(), payload.begin() + 13});
  ASSERT_FALSE(short_payload.has_value());
  EXPECT_EQ(short_payload.error().code, Code::device_error);
}

// The frequency correction packet (22, 4 bytes): the stored TCXO correction in ppm as a float (FW Protocol.hpp:529).
TEST(LibreVna, AFrequencyCorrectionParsesToItsPpm) {
  std::vector<std::uint8_t> payload(4);
  auto const two_five = static_cast<float>(2.5);
  std::memcpy(payload.data(), &two_five, sizeof(two_five));
  auto const ppm = parse_frequency_correction(payload);
  ASSERT_TRUE(ppm.has_value()) << ppm.error().message;
  EXPECT_FLOAT_EQ(ppm.value(), 2.5F);
  auto const short_payload = parse_frequency_correction({payload.begin(), payload.begin() + 3});
  ASSERT_FALSE(short_payload.has_value());
}

// Every rx packet of every recording decodes to the fields the document names; the never-send guard covers the tx
// lines only (NoLibreVnaRecordingContainsAnUnlistedPacket) — an rx table or correction packet is the device's answer
// to a read, not a send of the plugin.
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
  // through the bus match: one entry, in_use because the address is open.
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

// The USB link's receive loop over scripted bulk reads: each step is one read's libusb code and the bytes it moved;
// past the last step every read times out empty.
struct BulkScript {
  struct Step {
    int code;
    std::vector<std::uint8_t> bytes;
  };
  std::deque<Step> steps;
  int reads = 0;
  PacketDecoder decoder;
  std::chrono::steady_clock::time_point last_byte = std::chrono::steady_clock::now();

  [[nodiscard]] rfbench::device::Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) {
    return receive_packet(
        decoder, last_byte, timeout,
        [this](std::span<std::uint8_t> buffer, int &transferred, unsigned int wait_ms) {
          ++reads;
          if (steps.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds{wait_ms});
            return static_cast<int>(LIBUSB_ERROR_TIMEOUT);
          }
          Step const step = steps.front();
          steps.pop_front();
          std::ranges::copy(step.bytes, buffer.begin());
          transferred = static_cast<int>(step.bytes.size());
          return step.code;
        },
        [] {});
  }
};

std::vector<std::uint8_t> ack_bytes() { return encode_packet(PacketType::Ack, {}).value(); }

TEST(LibreVnaUsbReceive, ASecondPacketOfOneBulkReadComesBackWithoutAnotherRead) {
  BulkScript script;
  auto pair = ack_bytes();
  auto const nack = encode_packet(PacketType::Nack, {}).value();
  pair.insert(pair.end(), nack.begin(), nack.end());
  script.steps = {{0, pair}};
  auto const first = script.receive(100ms);
  ASSERT_TRUE(first.has_value() && first->has_value());
  EXPECT_EQ((*first)->type, PacketType::Ack);
  auto const second = script.receive(0ms);
  ASSERT_TRUE(second.has_value() && second->has_value()) << "the second packet stayed in the decoder";
  EXPECT_EQ((*second)->type, PacketType::Nack);
  EXPECT_EQ(script.reads, 1);
}

TEST(LibreVnaUsbReceive, TheBytesOfATimedOutReadAreKept) {
  BulkScript script;
  auto const bytes = ack_bytes();
  script.steps = {{LIBUSB_ERROR_TIMEOUT, {bytes.begin(), bytes.begin() + 3}}, {0, {bytes.begin() + 3, bytes.end()}}};
  auto const packet = script.receive(100ms);
  ASSERT_TRUE(packet.has_value() && packet->has_value());
  EXPECT_EQ((*packet)->type, PacketType::Ack);
}

TEST(LibreVnaUsbReceive, APartialPacketThatStoppedGrowingIsDropped) {
  BulkScript script;
  auto const bytes = ack_bytes();
  script.steps = {{0, {bytes.front(), 0xF4, 0x01}}}; // the head of a 500 byte packet that the device never finishes
  auto const nothing = script.receive(10ms);
  ASSERT_TRUE(nothing.has_value());
  EXPECT_FALSE(nothing->has_value());
  script.last_byte -= 1s;
  script.steps = {{0, bytes}};
  auto const packet = script.receive(100ms);
  ASSERT_TRUE(packet.has_value() && packet->has_value());
  EXPECT_EQ((*packet)->type, PacketType::Ack);
  EXPECT_TRUE(script.decoder.empty()) << "the stale head stayed in front of the next packet";
}

TEST(LibreVnaUsbReceive, AFailedReadMapsToItsDeviceError) {
  for (auto const &[code, expected] : {std::pair{LIBUSB_ERROR_BUSY, rfbench::device::Code::busy},
                                       std::pair{LIBUSB_ERROR_ACCESS, rfbench::device::Code::io_error},
                                       std::pair{LIBUSB_ERROR_NO_DEVICE, rfbench::device::Code::disconnected},
                                       std::pair{LIBUSB_ERROR_PIPE, rfbench::device::Code::io_error}}) {
    BulkScript script;
    script.steps = {{code, {}}};
    auto const failed = script.receive(100ms);
    ASSERT_FALSE(failed.has_value()) << code;
    EXPECT_EQ(failed.error().code, expected) << code;
  }
}

} // namespace