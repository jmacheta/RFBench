// The register protocol: an opcode, a register address and little-endian data; only reads are answered.

#include "nanovna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <span>
#include <utility>

namespace rfbench::plugins::nanovna {

using namespace rfbench::device;

namespace {

enum class Opcode : std::uint8_t { indicate = 0x0d, read = 0x10, read_fifo = 0x18, write = 0x20, write_2 = 0x21, write_8 = 0x23 };

enum class Register : std::uint8_t {
  sweep_start = 0x00,
  sweep_step = 0x10,
  sweep_points = 0x20,
  values_per_frequency = 0x22,
  data_mode = 0x26,
  fifo = 0x30,
  level = 0x42,
  hardware = 0xf2,
  firmware_major = 0xf3,
  firmware_minor = 0xf4,
};

constexpr std::string_view indicated = "2"; // the answer to `indicate`; sent behind every read, because a read has no end mark
constexpr std::size_t flush_size = 8;       // no command is longer, so as many zeros end any half-sent one
constexpr std::uint8_t leave_usb_mode = 2;
constexpr std::uint8_t bootloader = 0xff; // the firmware version in it
constexpr unsigned byte_bits = 8;

constexpr std::size_t record_size = 32;
constexpr std::int64_t chunk_records = 16;
constexpr auto record_time = milliseconds(35); // the slowest
constexpr std::int64_t lost_sweeps = 4;        // give up when no whole sweep came in this many

constexpr double min_frequency_hz = 50e3;
constexpr std::int64_t most_points = 1024;
constexpr double most_averages = 255;
constexpr double v2_top_hz = 3e9;
constexpr double plus4_top_hz = 4.4e9;
constexpr double lite_top_hz = 6.3e9;
constexpr std::uint8_t plus4_hardware = 4;

double top_frequency(std::string_view product, std::uint8_t hardware) {
  if(product.contains("Lite")) {
    return lite_top_hz;
  }
  return hardware >= plus4_hardware ? plus4_top_hz : v2_top_hz;
}

std::uint8_t byte_at(std::string_view bytes, std::size_t index) { return static_cast<std::uint8_t>(bytes.at(index)); }

std::uint32_t word_at(std::string_view bytes, std::size_t index) {
  std::uint32_t word = 0;
  for(unsigned place = 0; place < sizeof word; ++place) {
    word |= std::uint32_t{byte_at(bytes, index + place)} << (byte_bits * place);
  }
  return word;
}

std::complex<double> complex_at(std::string_view bytes, std::size_t index) {
  return {static_cast<double>(static_cast<std::int32_t>(word_at(bytes, index))),
          static_cast<double>(static_cast<std::int32_t>(word_at(bytes, index + sizeof(std::uint32_t))))};
}

void append(std::string &out, Opcode opcode, Register target, std::uint64_t value, unsigned size) {
  out += static_cast<char>(opcode);
  out += static_cast<char>(target);
  for(unsigned place = 0; place < size; ++place) {
    out += static_cast<char>((value >> (byte_bits * place)) & 0xffU);
  }
}

std::uint64_t step_of(Window const &window) {
  return static_cast<std::uint64_t>(std::round((window.stop_hz - window.start_hz) / static_cast<double>(window.points - 1)));
}

class Registers final : public Instrument {
public:
  Registers(Line line, NanoVnaOptions options) : Instrument{std::move(line)}, options{std::move(options)} { max_points = most_points; }

  Registers(Registers const &) = delete;
  Registers &operator=(Registers const &) = delete;
  Registers(Registers &&) = delete;
  Registers &operator=(Registers &&) = delete;

  ~Registers() override {
    if(usb_mode) {
      std::string command;
      append(command, Opcode::write, Register::data_mode, leave_usb_mode, 1);
      std::ignore = line.send(command);
    }
  }

  Result<void> open(Progress &progress) override {
    if(auto const flushed = line.send(std::string(flush_size, '\0')); !flushed.has_value()) {
      return flushed;
    }
    line.drain();
    std::string command;
    for(Register const wanted : {Register::hardware, Register::firmware_major, Register::firmware_minor}) {
      append(command, Opcode::read, wanted, 0, 0);
    }
    auto const identity = ask(command, 3, reply_timeout, progress);
    if(!identity.has_value()) {
      return std::unexpected(identity.error());
    }
    auto const hardware = byte_at(*identity, 0);
    if(byte_at(*identity, 1) == bootloader) {
      return failure(Code::unsupported, "the device is in its firmware update mode");
    }
    firmware = std::format("{}.{}, hardware {}", byte_at(*identity, 1), byte_at(*identity, 2), hardware);
    frequencies = Range{.min = min_frequency_hz, .max = options.max_frequency_hz.value_or(top_frequency(options.product, hardware)), .step = 1};
    loaded = Window{.start_hz = 1e6, .stop_hz = std::min(v2_top_hz, frequencies.max), .points = default_points};

    Parameter averages = param("average.count", "Average count", Type::integer, "", "", true);
    averages.description = "The measurements taken and averaged at each frequency.";
    averages.ranges = {Range{.min = 1, .max = most_averages, .step = 1}};
    averages.default_value = Value{std::int64_t{1}};
    averages.group = "bandwidth";
    Parameter level = param("generator.drive", "Drive", Type::choice, "", "", true);
    level.description = "The source level above 140 MHz, below the highest.";
    level.choices = {Choice{.id = "3", .label = "Maximum", .tag_value = ""}, Choice{.id = "2", .label = "−3 dB", .tag_value = ""},
                     Choice{.id = "1", .label = "−6 dB", .tag_value = ""}, Choice{.id = "0", .label = "−9 dB", .tag_value = ""}};
    level.group = "generator";
    parameters = {averages, level};
    values = {{averages.id, Value{std::int64_t{1}}}, {level.id, Value{}}}; // the register does not tell the level before one was set
    return {};
  }

  Result<void> refresh(Id const & /*id*/, Progress & /*progress*/) override { return {}; }

  Result<void> set(Id const &id, Value const &value, Progress &progress) override {
    auto const held = std::ranges::find(values, id, &std::pair<Id, Value>::first);
    RFBENCH_ASSERT(held != values.end());
    if(id == "average.count") {
      held->second = Value{std::clamp(std::get<std::int64_t>(value), std::int64_t{1}, static_cast<std::int64_t>(most_averages))};
      return {}; // a sweep sends it with its window
    }
    std::string command;
    append(command, Opcode::write, Register::level, static_cast<std::uint64_t>(std::get<std::string>(value).front() - '0'), 1);
    append(command, Opcode::read, Register::level, 0, 0);
    auto const reply = ask(command, 1, reply_timeout, progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    auto const *const drive = find_parameter(parameters, id);
    auto told = std::to_string(byte_at(*reply, 0));
    if(drive == nullptr || !std::ranges::contains(drive->choices, told, &Choice::id)) {
      return failure(Code::device_error, "the device answered the level " + told, id);
    }
    held->second = std::move(told);
    return {};
  }

  // The device sweeps on by itself: its records are taken in order, and a hole starts the sweep again at the next record 0.
  Result<void> advance(Sweep &sweep, Progress &progress) override {
    if(configured != sweep.settings_sequence) {
      if(auto const written = configure(sweep); !written.has_value()) {
        return written;
      }
    }
    std::int64_t const points = sweep.window.points;
    std::int64_t const each = averages();
    std::int64_t const missing = ((points - static_cast<std::int64_t>(sweep.s11.size())) * each) - taken;
    RFBENCH_ASSERT(missing > 0);
    std::int64_t const count = std::min(missing, chunk_records);
    std::string command;
    append(command, Opcode::read_fifo, Register::fifo, static_cast<std::uint64_t>(count), 1);
    auto const reply = ask(command, static_cast<std::size_t>(count) * record_size, reply_timeout + (count * record_time), progress);
    if(!reply.has_value()) {
      configured.reset();
      return std::unexpected(reply.error());
    }
    for(std::size_t offset = 0; offset < reply->size(); offset += record_size) {
      take(sweep, std::string_view{*reply}.substr(offset, record_size), each);
    }
    if(skipped > lost_sweeps * points * each) {
      configured.reset();
      return failure(Code::device_error, "the device sends no whole sweep");
    }
    return {};
  }

  void interrupted() override { configured.reset(); }

  [[nodiscard]] double last_frequency(Window const &swept) const override {
    return swept.start_hz + (static_cast<double>(step_of(swept)) * static_cast<double>(swept.points - 1));
  }

private:
  [[nodiscard]] std::int64_t averages() const { return std::get<std::int64_t>(*find_value(values, "average.count")); }

  /** `size` bytes of answer; the mark behind them may also stand among them. */
  Result<std::string> ask(std::string const &command, std::size_t size, milliseconds timeout, Progress const &progress) {
    if(auto const sent = line.send(command + static_cast<char>(Opcode::indicate)); !sent.has_value()) {
      return std::unexpected(sent.error());
    }
    std::string reply;
    while(reply.size() <= size) {
      auto part = line.until(indicated, timeout, progress);
      if(!part.has_value()) {
        line.drain();
        return part;
      }
      reply += *part;
    }
    if(reply.size() != size + 1) {
      line.drain();
      return failure(Code::device_error, std::format("the device answered {} bytes, not {}", reply.size(), size + 1));
    }
    reply.pop_back();
    return reply;
  }

  Result<void> configure(Sweep &sweep) {
    std::string command;
    append(command, Opcode::write_8, Register::sweep_start, static_cast<std::uint64_t>(sweep.window.start_hz), 8);
    append(command, Opcode::write_8, Register::sweep_step, step_of(sweep.window), 8);
    append(command, Opcode::write_2, Register::sweep_points, static_cast<std::uint64_t>(sweep.window.points), 2);
    append(command, Opcode::write_2, Register::values_per_frequency, static_cast<std::uint64_t>(averages()), 2);
    append(command, Opcode::write, Register::fifo, 0, 1); // any value empties it
    usb_mode = true;
    if(auto const sent = line.send(command); !sent.has_value()) {
      return sent;
    }
    configured = sweep.settings_sequence;
    skipped = 0;
    restart(sweep);
    return {};
  }

  void restart(Sweep &sweep) {
    sweep.s11.clear();
    sweep.s21.clear();
    taken = 0;
    sum_s11 = 0;
    sum_s21 = 0;
  }

  void take(Sweep &sweep, std::string_view record, std::int64_t each) {
    constexpr std::size_t reflected_at = 8;
    constexpr std::size_t through_at = 16;
    constexpr std::size_t index_at = 24;
    std::size_t const index = word_at(record, index_at) & 0xffffU;
    if(index != sweep.s11.size()) {
      skipped += 1 + static_cast<std::int64_t>(sweep.s11.size());
      restart(sweep);
      if(index != 0) {
        return;
      }
    }
    std::complex<double> const reference = complex_at(record, 0);
    sum_s11 += complex_at(record, reflected_at) / reference;
    sum_s21 += complex_at(record, through_at) / reference;
    if(++taken == each) {
      sweep.s11.emplace_back(sum_s11 / static_cast<double>(each));
      sweep.s21.emplace_back(sum_s21 / static_cast<double>(each));
      taken = 0;
      sum_s11 = 0;
      sum_s21 = 0;
      skipped = std::cmp_equal(sweep.s11.size(), sweep.window.points) ? 0 : skipped;
    }
  }

  NanoVnaOptions options;
  bool usb_mode = false;                   // the first sweep switches the screen of the device to it
  std::optional<std::uint64_t> configured; // the settings sequence the device sweeps under
  std::int64_t taken = 0;                  // the records of the point being averaged
  std::complex<double> sum_s11;
  std::complex<double> sum_s21;
  std::int64_t skipped = 0; // records that made no point since the last whole sweep
};

} // namespace

std::unique_ptr<Instrument> make_registers(Line line, NanoVnaOptions const &options) { return std::make_unique<Registers>(std::move(line), options); }

} // namespace rfbench::plugins::nanovna
