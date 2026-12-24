// The Touchstone 1.1 parser of fixture and calibration standard files: one or two ports, S-parameters, 50 ohm.

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <format>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// A two-port line: the frequency and four complex values; a one-port line: the frequency and one.
constexpr std::size_t network_numbers = 9;
constexpr std::size_t one_port_numbers = 3;
// A line of the noise data that may follow the network data.
constexpr std::size_t noise_numbers = 5;
constexpr double reference_ohm = 50;

// How the two numbers of a value read.
enum class Notation : std::uint8_t { magnitude_angle, db_angle, real_imag };

// The option line; the defaults are the format's.
struct Options {
  double unit = 1e9;
  Notation notation = Notation::magnitude_angle;
};

/**
 * The words of one line, without its comment.
 *
 * @param line the line
 *
 * @return the words
 */
std::vector<std::string_view> words_of(std::string_view line) {
  constexpr std::string_view blanks = " \t\r";
  line = line.substr(0, line.find('!'));
  std::vector<std::string_view> words;
  for(auto begin = line.find_first_not_of(blanks); begin != std::string_view::npos; begin = line.find_first_not_of(blanks, begin)) {
    auto const end = std::min(line.find_first_of(blanks, begin), line.size());
    words.push_back(line.substr(begin, end - begin));
    begin = end;
  }
  return words;
}

/**
 * A finite number that is the whole word.
 *
 * @param word the word, a leading `+` allowed
 *
 * @return the number, or nullopt
 */
std::optional<double> number(std::string_view word) {
  if(word.starts_with('+')) {
    word.remove_prefix(1);
  }
  double value = 0;
  auto const [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
  if(error != std::errc{} || end != word.data() + word.size() || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

/**
 * Reads the option line after its `#`.
 *
 * @param words the line's words, the first starting with `#`
 *
 * @return the options, or why the line is refused
 */
std::expected<Options, std::string> options_of(std::vector<std::string_view> words) {
  words.front().remove_prefix(1);
  Options options;
  for(std::size_t index = 0; index < words.size(); ++index) {
    std::string word{words[index]};
    std::ranges::transform(word, word.begin(),
                           [](char letter) { return letter >= 'a' && letter <= 'z' ? static_cast<char>(letter - 'a' + 'A') : letter; });
    if(word.empty() || word == "S") {
      continue;
    }
    if(word == "HZ") {
      options.unit = 1;
    } else if(word == "KHZ") {
      options.unit = 1e3;
    } else if(word == "MHZ") {
      options.unit = 1e6;
    } else if(word == "GHZ") {
      options.unit = 1e9;
    } else if(word == "MA") {
      options.notation = Notation::magnitude_angle;
    } else if(word == "DB") {
      options.notation = Notation::db_angle;
    } else if(word == "RI") {
      options.notation = Notation::real_imag;
    } else if(word == "R" && index + 1 < words.size()) {
      if(number(words[++index]) != reference_ohm) {
        return std::unexpected("the reference impedance is not 50 ohm");
      }
    } else if(word == "Y" || word == "Z" || word == "H" || word == "G") {
      return std::unexpected("only S-parameters are supported");
    } else {
      return std::unexpected("the option line is not understood");
    }
  }
  return options;
}

/**
 * One complex value of its two numbers.
 *
 * @param first the magnitude, the dB or the real part
 * @param second the angle in degrees or the imaginary part
 * @param notation which
 *
 * @return the value
 */
std::complex<double> value_of(double first, double second, Notation notation) {
  if(notation == Notation::real_imag) {
    return {first, second};
  }
  double const magnitude = notation == Notation::db_angle ? std::pow(10.0, first / 20.0) : first;
  double const angle = second * std::numbers::pi / 180.0;
  return {magnitude * std::cos(angle), magnitude * std::sin(angle)};
}

/**
 * One data line.
 *
 * @param words its words, at least one
 * @param ports the file's, 1 or 2
 * @param options the option line's
 * @param points the points read so far
 *
 * @return the line's point, nullopt where the noise data begins, or why the line is refused
 */
std::expected<std::optional<FixturePoint>, std::string> point_of(std::vector<std::string_view> const &words, unsigned ports, Options const &options,
                                                                 std::vector<FixturePoint> const &points) {
  std::array<double, network_numbers> values{};
  for(auto [index, word] : enumerate(words)) {
    auto const read = number(word);
    if(!read.has_value()) {
      return std::unexpected("not a number");
    }
    if(static_cast<std::size_t>(index) < values.size()) {
      values[static_cast<std::size_t>(index)] = read.value();
    }
  }
  FixturePoint point{.f = values[0] * options.unit};
  if(ports == 2 && words.size() == noise_numbers && !points.empty() && point.f <= points.back().f) {
    return std::nullopt; // the noise data starts at a frequency the network data has passed
  }
  std::size_t const expected = ports == 1 ? one_port_numbers : network_numbers;
  if(words.size() != expected) {
    return std::unexpected(ports == 1 ? "a one-port line holds 3 numbers" : "a two-port line holds 9 numbers");
  }
  if(point.f < 0 || (!points.empty() && point.f <= points.back().f)) {
    return std::unexpected("the frequencies are not ascending from 0");
  }
  for(auto [index, value] : enumerate(std::span(point.s).first((expected - 1) / 2))) {
    auto const first = 1 + (2 * static_cast<std::size_t>(index));
    value = value_of(values[first], values[first + 1], options.notation);
    if(!std::isfinite(value.real()) || !std::isfinite(value.imag())) {
      return std::unexpected("not a number");
    }
  }
  return point;
}

} // namespace

std::expected<std::vector<FixturePoint>, std::string> parse_touchstone(std::string_view text, unsigned ports) {
  std::vector<FixturePoint> points;
  std::optional<Options> options;
  std::size_t line_number = 0;
  auto const refuse = [&line_number](std::string_view why) { return std::unexpected(std::format("line {}: {}", line_number, why)); };
  for(auto const part : std::views::split(text, '\n')) {
    ++line_number;
    auto const words = words_of(std::string_view{part.begin(), part.end()});
    if(words.empty()) {
      continue;
    }
    if(words.front().starts_with('[')) {
      return refuse("Touchstone 2 is not supported");
    }
    if(words.front().starts_with('#')) {
      if(options.has_value()) {
        continue; // the format ignores a further option line
      }
      auto const read = options_of(words);
      if(!read.has_value()) {
        return refuse(read.error());
      }
      options = read.value();
      continue;
    }
    if(!options.has_value()) {
      return refuse("data before the option line");
    }
    auto const point = point_of(words, ports, *options, points);
    if(!point.has_value()) {
      return refuse(point.error());
    }
    if(!point->has_value()) {
      break;
    }
    points.push_back(point->value());
  }
  if(points.empty()) {
    return refuse("the file holds no data");
  }
  return points;
}

std::expected<std::vector<FixturePoint>, std::string> parse_s2p(std::string_view text) { return parse_touchstone(text, 2); }

} // namespace rfbench::measure
