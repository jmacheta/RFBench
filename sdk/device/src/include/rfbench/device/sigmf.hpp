#ifndef RFBENCH_DEVICE_SIGMF_HPP
#define RFBENCH_DEVICE_SIGMF_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

// IQ recordings as SigMF file pairs <name>.sigmf-data and <name>.sigmf-meta: what the server lists and the file plugin
// plays. Files come from anywhere, so everything read is checked.

namespace rfbench::device {

constexpr std::string_view sigmf_data_extension = ".sigmf-data";
constexpr std::string_view sigmf_meta_extension = ".sigmf-meta";
// A larger metadata file is refused.
constexpr std::size_t sigmf_max_meta_bytes = std::size_t{16} << 20U;
// A recording of more interleaved channels is refused.
constexpr std::size_t sigmf_max_channels = 32;

// One capture segment: samples from sample_start on were taken under these settings.
struct SigmfSegment {
  std::uint64_t sample_start = 0;
  std::uint64_t global_index = 0; // the sample's place in the original stream; lost samples make it run ahead
  double center = 0;              // Hz, 0 when the file does not say
  double rate = 0;                // samples per second
  std::string datetime = {};      // ISO 8601, "" when the file does not say
  bool gap = false;               // samples were lost just before this segment
};

// What a metadata file says. datatype is one of the supported ones, captures has at least one entry with sample_start 0.
struct SigmfMeta {
  std::string datatype;
  std::string hardware;
  std::vector<SigmfSegment> captures;
  std::size_t channels = 1;             // interleaved in the data file
  std::vector<std::string> labels = {}; // by channel, "" where the file names none
  bool complete = true;                 // false: the recorder did not get to the end
};

// A recording on disk.
struct SigmfRecording {
  std::filesystem::path data;
  std::filesystem::path meta;
  SigmfMeta info;
  std::uint64_t samples = 0; // whole samples per channel in the data file
  std::uint64_t bytes = 0;   // of both files
};

/**
 * The bytes of one complex sample of a datatype.
 *
 * @param datatype a SigMF datatype
 *
 * @return 8 (cf32_le), 4 (ci16_le), 2 (ci8, cu8), or 0 for a datatype that is not supported
 */
[[nodiscard]] std::size_t sigmf_sample_bytes(std::string_view datatype);

/**
 * Whether a text is a plain file name that stays inside its directory on Linux and Windows.
 *
 * @param name the name, without a directory
 *
 * @return true when it is not empty, not too long, does not start with a dot, is UTF-8 and has no separator, colon,
 * quote or control character
 */
[[nodiscard]] bool is_safe_file_name(std::string_view name);

/**
 * The path of a recording's file, its name taken as UTF-8 on every system.
 *
 * @param directory where the recordings are
 * @param name the file name
 * @param extension appended to the name
 *
 * @return the path
 */
[[nodiscard]] std::filesystem::path recording_path(std::filesystem::path const &directory, std::string_view name, std::string_view extension);

/**
 * The device address of a recording: "file:" and the name with '?', '&', '=' and '%' percent-encoded.
 *
 * @param name the recording's name
 *
 * @return the address
 */
[[nodiscard]] std::string recording_address(std::string_view name);

/**
 * Parses a metadata file. Complex samples of 1 to sigmf_max_channels interleaved channels in the data file itself are
 * accepted.
 *
 * @param text the file's content
 *
 * @return what it says, or Code::invalid_argument naming why it is refused
 */
[[nodiscard]] Result<SigmfMeta> parse_sigmf_meta(std::string_view text);

/**
 * Reads the recording of a name in a directory. The data of several channels has to hold whole samples of every channel,
 * unless the recording says it is not complete.
 *
 * @param directory the directory
 * @param name the file name without extension
 *
 * @return the recording, or why it cannot be read
 */
[[nodiscard]] Result<SigmfRecording> read_recording(std::filesystem::path const &directory, std::string_view name);

/**
 * The names of the recordings of a directory: every <name>.sigmf-meta with a safe name.
 *
 * @param directory the directory
 *
 * @return the names, sorted
 */
[[nodiscard]] std::vector<std::string> list_recordings(std::filesystem::path const &directory);

} // namespace rfbench::device

#endif
