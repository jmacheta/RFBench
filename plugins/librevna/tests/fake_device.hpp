#ifndef RFBENCH_LIBREVNA_FAKE_DEVICE_HPP
#define RFBENCH_LIBREVNA_FAKE_DEVICE_HPP

// The scripted stand-in for the LibreVNA of the unit tests (librevna.md §5): a stateful fake, scripted from the
// document, not recorded. It keeps the settings the plugin sent, answers the requests with Ack/DeviceInfo/DeviceStatus
// packets, and generates VNADatapoint/SpectrumAnalyzerResult packets for the sweeps it is told to run. FakeLink
// implements PacketLink over it, so a test keeps an inspectable handle while the device lives; the fake logs every
// packet it receives and flags a packet type it does not list or that is on the never-send list.

#include <chrono>
#include <complex>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rfbench/plugins/librevna/librevna_protocol.hpp"

namespace rfbench::librevna_test {

using namespace rfbench::device;
using namespace rfbench::plugins::librevna;

// What a session left running when the plugin opened it (librevna.md §2b).
enum class LeftSweep { none, vna, sa };

namespace fake_detail {

template <class T> void put(std::vector<std::uint8_t> &out, T value) {
  auto const *bytes = reinterpret_cast<std::uint8_t const *>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <class T> T at(std::span<std::uint8_t const> payload, std::size_t offset) {
  T value{};
  std::memcpy(&value, payload.data() + offset, sizeof(T));
  return value;
}

} // namespace fake_detail

class FakeDevice {
public:
  // The identity the DeviceInfo packet reports; the defaults are the bench unit's.
  std::uint16_t protocol_version = 14;
  std::uint8_t fw_major = 1;
  std::uint8_t fw_minor = 6;
  std::uint8_t fw_patch = 5;
  std::uint8_t hardware_version = 1;
  char hw_revision = 'B';
  std::uint64_t min_freq_hz = 0;
  std::uint64_t max_freq_hz = 6000000000;
  std::uint32_t min_ifbw_hz = 6;
  std::uint32_t max_ifbw_hz = 50000;
  std::uint32_t min_rbw_hz = 13;
  std::uint32_t max_rbw_hz = 111500;
  std::uint16_t max_points = 4501;
  std::int16_t cdbm_min = -4000;
  std::int16_t cdbm_max = 0;
  std::uint8_t num_ports = 2;
  std::uint16_t max_dwell_time_us = 10239;

  // The status the DeviceStatus packets report.
  bool source_locked = true;
  bool lo_locked = true;
  bool adc_overload = false;
  bool unlevel = false;
  std::uint8_t temp_source = 30;
  std::uint8_t temp_lo = 31;
  std::uint8_t temp_mcu = 32;

  // What a session left running at open, for the observation window (librevna.md §2b).
  LeftSweep left_sweep = LeftSweep::none;

  // The values the generated points carry: the receiver values of every stage, and the analyzer's port 1 level.
  std::complex<double> p1{0.5, 0.0};
  std::complex<double> p2{0.25, 0.0};
  std::complex<double> reference{1.0, 0.0}; // the reference value, which carries all the port bits
  float sa_level = 1.0F;                    // linear, where 1.0 = 0 dBm
  std::optional<float> second_pass_level;  // the level of the second and later passes, for the averaging tests
  std::int64_t step_us = 1000;             // the zero-span time one point is apart

  // Scripted losses and silence.
  std::optional<std::uint16_t> skip_point_at; // the point number the fake never sends (a middle point)
  bool silent = false;                        // the sweep generates nothing (the stall test)
  std::int64_t budget = -1;                   // generate at most this many points, then go silent
  std::optional<std::int64_t> announce_after; // after this many generated points, a status packet of the current script
  std::optional<std::int64_t> status_after_points; // a RequestDeviceStatus answers after this many generated points

  // Failures the link reports instead of answering.
  std::optional<Error> fail_send;
  std::optional<Error> fail_receive;

  // The first send of this type is not answered with an Ack, as the device's full transmit FIFO drops it (FW usb.c:244);
  // the drop happens once and the second send is answered.
  std::optional<PacketType> drop_first_ack;

  // The first request of this type is answered with its Ack but not its data packet, dropped the same way; the drop
  // happens once and the second request is answered fully.
  std::optional<PacketType> drop_first_data;

  // The last settings the plugin sent, as the fake generated them.
  enum class Kind { none, vna, sa };
  Kind kind = Kind::none;
  std::uint64_t f_start = 0;
  std::uint64_t f_stop = 0;
  std::int64_t points = 0;
  std::int64_t stage_count = 1; // the network analyzer's stages of the last SweepSettings
  std::int16_t cdbm = 0;
  bool zero_span = false;
  std::uint8_t window = 1;     // the analyzer's last DFT window
  std::uint8_t detector = 0;   // the analyzer's last detector
  bool tracking_generator = false;
  std::uint8_t tracking_port = 0;
  std::int64_t tracking_offset = 0;
  std::int16_t tracking_power = 0;

  // The last Generator packet's fields.
  std::uint64_t generator_frequency = 0;
  std::int16_t generator_cdbm = 0;
  std::uint8_t generator_port = 0;
  bool generator_amplitude_correction = false;
  std::int64_t generator_sends = 0;

  /**
   * Answers one packet the way the firmware does: the requests with Ack and the data packet, the settings packets with
   * Ack and the sweep they start, SetIdle by stopping it. A packet type the plugin does not list, or one on the
   * never-send list, is flagged and refused.
   *
   * @param packet what the plugin sent
   *
   * @return nothing, or why the fake refused it
   */
  [[nodiscard]] Result<void> send(Packet const &packet) {
    std::scoped_lock const lock{mutex};
    if (fail_send.has_value()) {
      return std::unexpected{*fail_send};
    }
    sent.push_back(packet);
    if (is_never_sent(packet.type)) {
      never_sent.push_back(std::string{packet_name(packet.type)});
      return std::unexpected{Error{.code = Code::device_error, .message = "fake: refusing " + std::string{packet_name(packet.type)}, .id = ""}};
    }
    if (!is_listed(packet.type)) {
      unlisted.push_back(std::string{packet_name(packet.type)});
      return std::unexpected{Error{.code = Code::device_error, .message = "fake: " + std::string{packet_name(packet.type)} + " is not listed", .id = ""}};
    }
    bool const drop_ack = drop_first_ack.has_value() && *drop_first_ack == packet.type;
    if (drop_ack) {
      drop_first_ack.reset();
    }
    auto const queue_ack = [&]() {
      if (!drop_ack) {
        queue(Packet{.type = PacketType::Ack, .payload = {}});
      }
    };
    switch (packet.type) {
    case PacketType::RequestDeviceInfo: {
      queue_ack();
      bool const drop_data = drop_first_data.has_value() && *drop_first_data == packet.type;
      if (drop_data) {
        drop_first_data.reset();
      } else {
        queue(Packet{.type = PacketType::DeviceInfo, .payload = build_device_info()});
      }
      break;
    }
    case PacketType::RequestDeviceStatus: {
      queue_ack();
      bool const drop_data = drop_first_data.has_value() && *drop_first_data == packet.type;
      if (drop_data) {
        drop_first_data.reset();
      } else if (status_after_points.has_value()) {
        points_until_status = *status_after_points; // the status waits for the points beside it
      } else {
        queue(Packet{.type = PacketType::DeviceStatus, .payload = build_device_status()});
      }
      break;
    }
    case PacketType::SetIdle:
      sweeping = false;
      queue_ack();
      break;
    case PacketType::SweepSettings: {
      if (packet.payload.size() < 31) {
        return std::unexpected{Error{.code = Code::device_error, .message = "fake: a short SweepSettings payload", .id = ""}};
      }
      kind = Kind::vna;
      f_start = fake_detail::at<std::uint64_t>(packet.payload, 0);
      f_stop = fake_detail::at<std::uint64_t>(packet.payload, 8);
      points = fake_detail::at<std::uint16_t>(packet.payload, 16);
      cdbm = fake_detail::at<std::int16_t>(packet.payload, 22);
      stage_count = static_cast<std::int64_t>(fake_detail::at<std::uint16_t>(packet.payload, 25) & 0x07) + 1;
      zero_span = f_start == f_stop;
      gen_next = 0;
      gen_pass = 0;
      sweeping = true;
      queue_ack();
      break;
    }
    case PacketType::SpectrumAnalyzerSettings: {
      if (packet.payload.size() < 34) {
        return std::unexpected{Error{.code = Code::device_error, .message = "fake: a short SpectrumAnalyzerSettings payload", .id = ""}};
      }
      kind = Kind::sa;
      f_start = fake_detail::at<std::uint64_t>(packet.payload, 0);
      f_stop = fake_detail::at<std::uint64_t>(packet.payload, 8);
      points = fake_detail::at<std::uint16_t>(packet.payload, 20);
      auto const config = fake_detail::at<std::uint16_t>(packet.payload, 22);
      window = static_cast<std::uint8_t>(config & 0x03);
      detector = static_cast<std::uint8_t>((config >> 3) & 0x07);
      tracking_generator = (config & 0x100) != 0;
      tracking_port = static_cast<std::uint8_t>((config >> 10) & 0x03);
      tracking_offset = fake_detail::at<std::int64_t>(packet.payload, 24);
      tracking_power = fake_detail::at<std::int16_t>(packet.payload, 32);
      cdbm = 0;
      zero_span = f_start == f_stop;
      gen_next = 0;
      gen_pass = 0;
      sweeping = true;
      queue_ack();
      break;
    }
    case PacketType::Generator: {
      if (packet.payload.size() < 11) {
        return std::unexpected{Error{.code = Code::device_error, .message = "fake: a short Generator payload", .id = ""}};
      }
      generator_frequency = fake_detail::at<std::uint64_t>(packet.payload, 0);
      generator_cdbm = fake_detail::at<std::int16_t>(packet.payload, 8);
      auto const config = fake_detail::at<std::uint8_t>(packet.payload, 10);
      generator_port = static_cast<std::uint8_t>(config & 0x07);
      generator_amplitude_correction = (config & 0x08) != 0;
      ++generator_sends;
      queue_ack();
      break;
    }
    default:
      break;
    }
    return {};
  }

  /**
   * Serves one packet: an answer the fake queued, else the next point of the sweep it is told to run; a sweep that
   * generates nothing sleeps for the timeout, as a silent device does.
   *
   * @param timeout how long to wait at most
   *
   * @return the packet, nothing when the fake has none, or the injected failure
   */
  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) {
    {
      std::scoped_lock const lock{mutex};
      if (fail_receive.has_value()) {
        return std::unexpected{*fail_receive};
      }
      if (!responses.empty()) {
        Packet packet = responses.front();
        responses.erase(responses.begin());
        return packet;
      }
      if (auto packet = next_point()) {
        return packet;
      }
    }
    std::this_thread::sleep_for(timeout);
    return std::nullopt;
  }

  /** Drops what a stopped sweep left: the answers that are no longer needed. */
  void discard_input() {
    std::scoped_lock const lock{mutex};
    responses.clear();
  }

  // What the test looks at after the calls.
  [[nodiscard]] std::vector<Packet> sent_packets() const {
    std::scoped_lock const lock{mutex};
    return sent;
  }
  [[nodiscard]] std::vector<std::string> unlisted_packets() const {
    std::scoped_lock const lock{mutex};
    return unlisted;
  }
  [[nodiscard]] std::vector<std::string> never_sent_packets() const {
    std::scoped_lock const lock{mutex};
    return never_sent;
  }
  [[nodiscard]] std::int64_t generated_points() const {
    std::scoped_lock const lock{mutex};
    return generated;
  }
  [[nodiscard]] bool device_sweeping() const {
    std::scoped_lock const lock{mutex};
    return sweeping;
  }
  [[nodiscard]] std::int64_t passes_generated() const {
    std::scoped_lock const lock{mutex};
    return gen_pass;
  }

private:
  mutable std::mutex mutex;
  std::vector<Packet> sent;
  std::vector<Packet> responses;
  std::vector<std::string> unlisted;
  std::vector<std::string> never_sent;
  bool sweeping = false;
  bool started = false; // the left sweep of an open is configured at the first receive
  std::int64_t generated = 0;
  std::uint16_t gen_next = 0;
  std::int64_t gen_pass = 0;
  std::int64_t points_until_status = -1;

  static bool is_listed(PacketType type) {
    // The packet types the plugin can send (librevna.md §5).
    switch (type) {
    case PacketType::RequestDeviceInfo:
    case PacketType::RequestDeviceStatus:
    case PacketType::SetIdle:
    case PacketType::SweepSettings:
    case PacketType::SpectrumAnalyzerSettings:
    case PacketType::Generator:
      return true;
    default:
      return false;
    }
  }

  void queue(Packet packet) { responses.push_back(std::move(packet)); }

  std::vector<std::uint8_t> build_device_info() const {
    std::vector<std::uint8_t> payload;
    fake_detail::put<std::uint16_t>(payload, protocol_version);
    fake_detail::put<std::uint8_t>(payload, fw_major);
    fake_detail::put<std::uint8_t>(payload, fw_minor);
    fake_detail::put<std::uint8_t>(payload, fw_patch);
    fake_detail::put<std::uint8_t>(payload, hardware_version);
    fake_detail::put<char>(payload, hw_revision);
    fake_detail::put<std::uint64_t>(payload, min_freq_hz);
    fake_detail::put<std::uint64_t>(payload, max_freq_hz);
    fake_detail::put<std::uint32_t>(payload, min_ifbw_hz);
    fake_detail::put<std::uint32_t>(payload, max_ifbw_hz);
    fake_detail::put<std::uint16_t>(payload, max_points);
    fake_detail::put<std::int16_t>(payload, cdbm_min);
    fake_detail::put<std::int16_t>(payload, cdbm_max);
    fake_detail::put<std::uint32_t>(payload, min_rbw_hz);
    fake_detail::put<std::uint32_t>(payload, max_rbw_hz);
    fake_detail::put<std::uint8_t>(payload, 0);            // the amplitude correction points, unused
    fake_detail::put<std::uint64_t>(payload, 18000000000); // the harmonic frequency limit, unused
    fake_detail::put<std::uint8_t>(payload, num_ports);
    fake_detail::put<std::uint16_t>(payload, max_dwell_time_us);
    return payload;
  }

  std::vector<std::uint8_t> build_device_status() const {
    std::vector<std::uint8_t> payload;
    // The hardware 1 status byte: the FPGA configured, then the four flags the plugin maps (FW Protocol.hpp:224).
    std::uint8_t flags = 0x04;
    if (source_locked) {
      flags |= 0x08;
    }
    if (lo_locked) {
      flags |= 0x10;
    }
    if (adc_overload) {
      flags |= 0x20;
    }
    if (unlevel) {
      flags |= 0x40;
    }
    fake_detail::put<std::uint8_t>(payload, flags);
    fake_detail::put<std::uint8_t>(payload, temp_source);
    fake_detail::put<std::uint8_t>(payload, temp_lo);
    fake_detail::put<std::uint8_t>(payload, temp_mcu);
    fake_detail::put<std::uint16_t>(payload, 0); // the two bytes the union fills beyond hardware 1's fields
    return payload;
  }

  // The next point of the sweep, or nothing when the fake generates none now.
  std::optional<Packet> next_point() {
    if (!started && left_sweep != LeftSweep::none) {
      // A session left a sweep running: configure generation as if its settings packet had arrived.
      started = true;
      if (left_sweep == LeftSweep::vna) {
        kind = Kind::vna;
        f_start = 400000000;
        f_stop = 500000000;
        points = 11;
        cdbm = -3000;
        stage_count = 1;
      } else {
        kind = Kind::sa;
        f_start = 950000000;
        f_stop = 1050000000;
        points = 1001;
        stage_count = 0;
      }
      zero_span = f_start == f_stop;
      gen_next = 0;
      gen_pass = 0;
      sweeping = true;
    }
    if (!sweeping || silent || points <= 0) {
      return std::nullopt;
    }
    if (budget >= 0 && generated >= budget) {
      return std::nullopt;
    }
    while (skip_point_at.has_value() && gen_next == *skip_point_at) {
      ++gen_next; // the scripted loss: this point number is never sent
    }
    auto const point = gen_next;
    ++gen_next;
    ++generated;
    if (gen_next >= points) {
      gen_next = 0;
      ++gen_pass; // the device repeats its sweep until SetIdle (librevna.md §3)
    }
    if (announce_after.has_value() && generated == *announce_after) {
      responses.push_back(Packet{.type = PacketType::DeviceStatus, .payload = build_device_status()});
    }
    if (points_until_status >= 0 && --points_until_status == 0) {
      responses.push_back(Packet{.type = PacketType::DeviceStatus, .payload = build_device_status()});
    }
    return kind == Kind::vna ? vna_point(point) : sa_point(point);
  }

  // The frequency or zero-span time one point carries, as the firmware computes it (FW VNA.cpp:59, SpectrumAnalyzer.cpp:458).
  std::int64_t point_frequency(std::uint16_t point) const {
    if (zero_span) {
      return static_cast<std::int64_t>(point) * step_us;
    }
    auto const span = static_cast<std::int64_t>(f_stop) - static_cast<std::int64_t>(f_start);
    auto const steps = std::max<std::int64_t>(points - 1, 1);
    return static_cast<std::int64_t>(f_start) + span * static_cast<std::int64_t>(point) / steps;
  }

  Packet vna_point(std::uint16_t point) {
    std::vector<std::uint8_t> payload;
    fake_detail::put<std::int64_t>(payload, point_frequency(point));
    fake_detail::put<std::int16_t>(payload, cdbm);
    fake_detail::put<std::uint16_t>(payload, point);
    // Three arrays of equal length, as the firmware lays them out (FW Protocol.hpp:48): the port 1, port 2 and
    // reference value of every stage, the reference carrying all the port bits (FW VNA.cpp:375).
    std::vector<float> reals;
    std::vector<float> imags;
    std::vector<std::uint8_t> descr;
    for (std::int64_t stage = 0; stage < stage_count; ++stage) {
      for (auto const &[value, mask] : {std::pair{p1, std::uint8_t{0x01}}, {p2, std::uint8_t{0x02}}, {reference, std::uint8_t{0x13}}}) {
        reals.push_back(static_cast<float>(value.real()));
        imags.push_back(static_cast<float>(value.imag()));
        descr.push_back(static_cast<std::uint8_t>((static_cast<std::uint8_t>(stage) << 5) | mask));
      }
    }
    for (float value : reals) {
      fake_detail::put<float>(payload, value);
    }
    for (float value : imags) {
      fake_detail::put<float>(payload, value);
    }
    payload.insert(payload.end(), descr.begin(), descr.end());
    return Packet{.type = PacketType::VNADatapoint, .payload = std::move(payload)};
  }

  Packet sa_point(std::uint16_t point) {
    std::vector<std::uint8_t> payload;
    auto const level = gen_pass >= 1 && second_pass_level.has_value() ? *second_pass_level : sa_level;
    fake_detail::put<float>(payload, level); // port 1, the channel the schema describes
    fake_detail::put<float>(payload, 0.0F);
    fake_detail::put<float>(payload, 0.0F);
    fake_detail::put<float>(payload, 0.0F);
    fake_detail::put<std::int64_t>(payload, point_frequency(point));
    fake_detail::put<std::uint16_t>(payload, point);
    return Packet{.type = PacketType::SpectrumAnalyzerResult, .payload = std::move(payload)};
  }
};

// The PacketLink over a shared FakeDevice, so a test keeps its handle while the plugin owns the link.
class FakeLink final : public PacketLink {
public:
  explicit FakeLink(std::shared_ptr<FakeDevice> device) : device_{std::move(device)} {}
  FakeLink(FakeLink const &) = delete;
  FakeLink &operator=(FakeLink const &) = delete;

  [[nodiscard]] Result<void> send(Packet const &packet) override { return device_->send(packet); }
  [[nodiscard]] Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) override { return device_->receive(timeout); }
  void discard_input() override { device_->discard_input(); }

private:
  std::shared_ptr<FakeDevice> device_;
};

} // namespace rfbench::librevna_test

#endif