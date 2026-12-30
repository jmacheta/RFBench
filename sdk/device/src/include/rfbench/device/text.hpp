#ifndef RFBENCH_DEVICE_TEXT_HPP
#define RFBENCH_DEVICE_TEXT_HPP

#include <optional>
#include <string_view>
#include <vector>

// The reading of an instrument's and a file's text.

namespace rfbench::device {

/** Without the blanks (space, tab, CR, LF) at both ends. */
[[nodiscard]] std::string_view trim(std::string_view text);
/** The trimmed parts; an empty text has none. */
[[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator);
/** The whole text as a finite number, blanks around it and a leading `+` allowed. */
[[nodiscard]] std::optional<double> parse_number(std::string_view text);

} // namespace rfbench::device

#endif
