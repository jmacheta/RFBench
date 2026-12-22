// The parser of the coefficient files: the Touchstone subset the LibreCAL writes. The input comes from the device's
// storage, which a user can write, so every line is checked.

#include "librecal_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <string>
#include <system_error>

namespace rfbench::plugins::librecal {

using namespace rfbench::device;

namespace {

constexpr double hz_per_ghz = 1e9;

std::unexpected<Error> bad(std::string const &what) {
  return std::unexpected(Error{.code = Code::device_error, .message = "librecal: coefficient file: " + what, .id = ""});
}

// The words of a line, split at spaces, tabs and the carriage return.
std::vector<std::string_view> words(std::string_view text) {
  constexpr std::string_view blanks = " \t\r";
  std::vector<std::string_view> found;
  for (auto start = text.find_first_not_of(blanks); start != std::string_view::npos;) {
    auto const end = text.find_first_of(blanks, start);
    found.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
    start = text.find_first_not_of(blanks, end);
  }
  return found;
}

bool same_word(std::string_view left, std::string_view right) {
  return std::ranges::equal(left, right, [](unsigned char first, unsigned char second) { return std::tolower(first) == std::tolower(second); });
}

} // namespace

Result<Table> parse_coefficients(std::string_view file, std::size_t ports, std::size_t points) { // NOLINT(bugprone-easily-swappable-parameters): the two counts the caller knows about a file
  Table table;
  table.columns = {"frequency", "s11_re", "s11_im"};
  if (ports == 2) {
    table.columns.insert(table.columns.end(), {"s21_re", "s21_im", "s12_re", "s12_im", "s22_re", "s22_im"});
  }
  bool option_line = false;
  double previous_hz = -1;
  for (auto const part : std::views::split(file, '\n')) {
    std::string_view const text{part.begin(), part.end()};
    auto const found = words(text);
    if (found.empty() || found.front().starts_with('!')) {
      continue;
    }
    if (found.front().starts_with('#')) {
      constexpr std::array<std::string_view, 6> expected{"#", "GHz", "S", "RI", "R", "50.0"};
      if (option_line || !std::ranges::equal(found, expected, same_word)) {
        return bad("the option line is not '# GHz S RI R 50.0'");
      }
      option_line = true;
      continue;
    }
    if (!option_line) {
      return bad("data before the option line");
    }
    if (found.size() != table.columns.size()) {
      return bad("a line with " + std::to_string(found.size()) + " values, not " + std::to_string(table.columns.size()));
    }
    std::vector<Scalar> row;
    row.reserve(found.size());
    for (auto const word : found) {
      double value = 0;
      auto const [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
      if (error != std::errc{} || end != word.data() + word.size() || !std::isfinite(value)) {
        return bad("'" + std::string{word} + "' is no number");
      }
      row.emplace_back(value);
    }
    double const frequency_hz = std::get<double>(row.front()) * hz_per_ghz;
    if (frequency_hz <= previous_hz || !std::isfinite(frequency_hz) || frequency_hz < 0) {
      return bad("the frequency does not rise");
    }
    previous_hz = frequency_hz;
    row.front() = frequency_hz;
    table.rows.push_back(std::move(row));
  }
  if (table.rows.size() != points || points == 0) {
    return bad(std::to_string(table.rows.size()) + " points where the device announced " + std::to_string(points));
  }
  return table;
}

} // namespace rfbench::plugins::librecal
