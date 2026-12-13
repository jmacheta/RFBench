// The librevna plugin's pure functions, discovery and module (doc/plugins/librevna.md §1, §2, §5). The replies of the fake GUI are
// scripted from the document, not recorded; no GUI is started, no socket is opened and no hardware is touched here.

#include <filesystem>
#include <print>
#include <fstream>
#include <string>
#include <vector>

#include <sys/stat.h>

#include <gtest/gtest.h>

#include "rfbench/device/plugin.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;

TEST(LibreVna, ALibreVnaLocatorParsesTheSerialForm) {
  auto const locator = parse_librevna_locator("209D30805532");
  ASSERT_TRUE(locator.has_value());
  EXPECT_EQ(locator->serial, "209D30805532");
  EXPECT_EQ(locator->host, "");
  EXPECT_EQ(locator->port, 0);
}

TEST(LibreVna, ALibreVnaLocatorParsesTheAttachForm) {
  auto const locator = parse_librevna_locator("127.0.0.1:19542");
  ASSERT_TRUE(locator.has_value());
  EXPECT_EQ(locator->serial, "");
  EXPECT_EQ(locator->host, "127.0.0.1");
  EXPECT_EQ(locator->port, 19542);
  auto const named = parse_librevna_locator("bench-pc.local:1");
  ASSERT_TRUE(named.has_value());
  EXPECT_EQ(named->host, "bench-pc.local");
  EXPECT_EQ(named->port, 1);
  EXPECT_EQ(parse_librevna_locator("host:65535")->port, 65535);
}

TEST(LibreVna, ALibreVnaLocatorRefusesEveryFaultyPartAndNamesIt) {
  struct Case {
    std::string text;
    std::string names;
  };
  for (auto const &[text, names] : std::vector<Case>{{"", "serial"},
                                                     {"20 9D", "serial"},
                                                     {"209D-3080", "serial"},
                                                     {":19542", "host"},
                                                     {"host name:19542", "host"},
                                                     {"host:", "port"},
                                                     {"host:0", "port"},
                                                     {"host:65536", "port"},
                                                     {"host:12ab", "port"},
                                                     {"host:-5", "port"},
                                                     {"a:1:2", "more than one"}}) {
    auto const locator = parse_librevna_locator(text);
    ASSERT_FALSE(locator.has_value()) << text;
    EXPECT_EQ(locator.error().code, Code::invalid_argument) << text;
    EXPECT_NE(locator.error().message.find(names), std::string::npos) << text << ": " << locator.error().message;
  }
}

TEST(LibreVna, ALibreVnaIdnIsRecognized) {
  EXPECT_TRUE(is_librevna_idn("LibreVNA,LibreVNA-GUI,Not connected,1.6.5"));
  EXPECT_TRUE(is_librevna_idn("LibreVNA,LibreVNA-GUI,209D30805532,1.6.5"));
  EXPECT_FALSE(is_librevna_idn("LibreVNA,LibreVNA-GUI,1.6.5"));
  EXPECT_FALSE(is_librevna_idn("LibreVNA,LibreVNA-GUI,a,b,c"));
  EXPECT_FALSE(is_librevna_idn("Rohde&Schwarz,FSH20,120655/030,V3.50"));
  EXPECT_FALSE(is_librevna_idn("LibreVNA,LibreCAL,x,y"));
  EXPECT_FALSE(is_librevna_idn(""));
}

TEST(LibreVna, TheNeverSendListIsRefusedInEverySpelling) {
  for (std::string const command : {"*RST", "*rst", "DEV:UPDATE", "DEVice:UPDATE x.bin", "MAN:LO1:FREQ 1000000", "MANual:STATUS?", "DEV:SETUP:SAVE a",
                                    "DEV:SETUP:LOAD? a", "VNA:CAL:SAVE a", "VNA:CAL:LOAD? a", "VNA:CAL:KIT:LOAD a", "DEV:PREF", "DEV:APPLYPREF"}) {
    EXPECT_TRUE(is_never_sent(command)) << command;
  }
}

TEST(LibreVna, EveryCommandThePluginSendsPassesTheGuard) {
  for (std::string const command :
       {"*IDN?", "*CLS", "*ESR?", "DEV:CONN?", "DEV:LIST?", "DEV:CONN 209D30805532", "DEV:DISC", "DEV:MODE?", "DEV:MODE VNA", "DEV:MODE SA", "DEV:MODE GEN",
        "DEV:INF:FWREV?", "DEV:INF:LIM:MAXP?", "DEV:STA:ADCOVER?", "VNA:ACQ:SINGLE TRUE", "SA:ACQ:STOP", "VNA:ACQ:RUN", "SA:ACQ:FIN?", "VNA:SWEEP FREQUENCY",
        "VNA:FREQ:START 400000000", "VNA:ACQ:POINTS 101", "VNA:ACQ:IFBW 10000", "VNA:STIM:LVL -30", "VNA:TRAC:DEL S12", "VNA:CAL:ACTIVE?", "SA:ACQ:RBW 100000",
        "SA:TRAC:TYPE PORT1 OVERWRITE", "SA:TRACK:EN TRUE", "SA:TRACK:EN FALSE", "SA:TRACK:LVL -20", "SA:TRACK:OFF 1000", "SA:TRACK:PORT 2", "GEN:FREQ 433920000",
        "GEN:LVL -40", "GEN:PORT 0", "GEN:PORT 1", "GEN:PORT 2", "GEN:FREQ?", "GEN:PORT?"}) {
    EXPECT_FALSE(is_never_sent(command)) << command;
  }
}

// The recordings of tests/data (made by the hardware tests) hold only commands the document lists: the fake GUI knows exactly those.
TEST(LibreVna, NoLibreVnaRecordingContainsAnUnlistedCommand) {
  int commands = 0;
  for (auto const &entry : std::filesystem::directory_iterator{RFBENCH_UT_LIBREVNA_DATA}) {
    if (entry.path().extension() != ".jsonl") {
      continue;
    }
    std::ifstream file{entry.path()};
    std::string line;
    while (std::getline(file, line)) {
      if (line.find(R"("dir":"tx")") == std::string::npos) {
        continue;
      }
      auto const begin = line.find(R"("data":")") + 8;
      std::string const command = line.substr(begin, line.find(R"(\n")", begin) - begin);
      FakeGui probe;
      probe.receive(command + "\n");
      EXPECT_TRUE(probe.unlisted().empty()) << entry.path().filename() << ": " << command;
      EXPECT_FALSE(is_never_sent(command)) << entry.path().filename() << ": " << command;
      ++commands;
    }
  }
  std::println("checked {} recorded commands", commands);
}

DiscoveryContext usb_context() {
  DiscoveryContext context;
  context.usb = {rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4121, .serial = "209D30805532", .product = "VNA", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4122, .serial = "CAL1", .product = "LibreCAL", .manufacturer = ""},
                 rfbench::transport::UsbDevice{.vendor_id = 0x1209, .product_id = 0x4121, .serial = "", .product = "VNA", .manufacturer = ""}};
  context.configured = {"librevna:127.0.0.1:19542", "librevna:LocalHost:5000", "librevna:localhost:5000", "librevna:209D30805532", "librevna:bad:port",
                        "sim:analyzer"};
  context.open = {"librevna:209D30805532"};
  return context;
}

TEST(LibreVna, ALibreVnaDiscoversUsbAndConfiguredAddresses) {
  auto const folder = std::filesystem::temp_directory_path() / ("librevna-ut-gui-" + std::to_string(::getpid()));
  std::filesystem::create_directories(folder);
  std::ofstream{folder / "LibreVNA-GUI"} << "#!/bin/sh\n";
  ::chmod((folder / "LibreVNA-GUI").c_str(), 0755);
  LibreVnaDriver driver{{folder}};
  auto const found = driver.discover(usb_context());
  std::filesystem::remove_all(folder);
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found.at(0).address, "librevna:209D30805532");
  EXPECT_EQ(found.at(0).serial, "209D30805532");
  EXPECT_TRUE(found.at(0).in_use);
  EXPECT_EQ(found.at(1).address, "librevna:127.0.0.1:19542");
  EXPECT_EQ(found.at(1).label, "LibreVNA-GUI 127.0.0.1:19542");
  EXPECT_FALSE(found.at(1).in_use);
  EXPECT_EQ(found.at(2).address, "librevna:LocalHost:5000");
}

TEST(LibreVna, ALibreVnaListsNoUsbDeviceWithoutAnInstalledGui) {
  LibreVnaDriver driver{{std::filesystem::temp_directory_path() / "librevna-ut-no-gui-here"}};
  auto const found = driver.discover(usb_context());
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found.at(0).address, "librevna:127.0.0.1:19542");
}

TEST(LibreVna, TheLibreVnaModuleLoads) {
  auto const library = PluginLibrary::load(RFBENCH_UT_MODULE_LIBREVNA);
  ASSERT_TRUE(library.has_value());
  EXPECT_EQ(library.value()->driver().name(), "librevna");
  DiscoveryContext const context;
  EXPECT_TRUE(library.value()->driver().discover(context).empty());
}

} // namespace
