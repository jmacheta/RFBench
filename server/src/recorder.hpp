#ifndef RFBENCH_SERVER_RECORDER_HPP
#define RFBENCH_SERVER_RECORDER_HPP

#include <chrono>
#include <complex>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/device/device.hpp"

// The recorder of one IQ stream: a byte-bounded queue of frames and a thread that writes them as a SigMF recording,
// the samples of several channels interleaved. A
// frame that finds the queue full is dropped and recorded as a gap, so the device never waits for the disk.

namespace rfbench::server {

// Where a recording stops; exactly one of the two is above 0.
struct RecordLimit {
  double seconds = 0;
  std::uint64_t bytes = 0; // of the data file
};

struct RecorderOptions {
  std::uint64_t disk_reserve = std::uint64_t{1} << 30U; // free bytes a recording leaves on the disk
  std::size_t queue_bytes = std::size_t{128} << 20U;    // samples waiting for the disk
  std::chrono::milliseconds period{500};                // of the status reports, the disk check and the metadata renewal
  std::size_t max_captures = 20000;                     // gaps and settings changes a metadata file holds
  // The free bytes of the disk of a directory; a test stands in for a full disk.
  std::function<std::uint64_t(std::filesystem::path const &)> free_space;
};

// How far a recording has come.
struct RecordStatus {
  std::string name;
  bool active = true;
  std::uint64_t bytes = 0; // of the data file
  double seconds = 0;      // of the samples written, per channel
  std::uint64_t gaps = 0;
  RecordLimit limit;
  std::string reason; // why it ended, "" while it runs
};

class Recorder {
public:
  // What a recording is started with.
  struct Setup {
    std::filesystem::path directory;
    std::string name;       // the files' name without extension
    device::Id stream;      // the iq stream recorded
    std::string hardware;   // the device's label
    std::string software;   // the server's name and version
    double rate = 0;        // the stream's sample rate at the start, 0 when unknown
    nlohmann::json level{}; // the level calibration's name and each channel's dBm − dBFS at the start, null without one
    RecordLimit limit;
    std::size_t channels = 1;                     // of the stream; every frame carries them all
    std::vector<std::string> channel_labels = {}; // by channel, or empty
  };
  using Report = std::function<void(RecordStatus const &)>;

  /**
   * Checks the disk, creates both files and starts the writer.
   *
   * @param setup the recording
   * @param options the bounds
   * @param report called on the writer thread every period and once more, with active false, when the recording ended
   *
   * @return the recorder, or why nothing can be recorded
   */
  [[nodiscard]] static device::Result<std::unique_ptr<Recorder>> start(Setup setup, RecorderOptions options, Report report);

  /** Ends the recording with what is queued and joins the writer; never under a lock report() takes. */
  ~Recorder();

  Recorder(Recorder const &) = delete;
  Recorder &operator=(Recorder const &) = delete;
  Recorder(Recorder &&) = delete;
  Recorder &operator=(Recorder &&) = delete;

  /**
   * Queues one frame of the stream; it never waits.
   *
   * @param frame the frame as the plugin delivered it
   * @param schema the schema whose tags name the centre and the sample rate in the frame's provenance
   */
  void push(std::shared_ptr<device::Frame const> frame, std::shared_ptr<device::Schema const> schema);

  /**
   * Asks the writer to write what is queued and end; the first reason stays.
   *
   * @param reason why
   */
  void stop(std::string reason);

  [[nodiscard]] RecordStatus status() const;
  [[nodiscard]] std::string const &name() const { return setup.name; }
  [[nodiscard]] device::Id const &stream() const { return setup.stream; }

private:
  struct Block {
    std::shared_ptr<device::Frame const> frame;
    std::shared_ptr<device::Schema const> schema;
  };

  Recorder(Setup recording, RecorderOptions bounds, Report on_report);

  void run();
  // Writes one frame's samples; returns why the recording ends here, "" when it goes on.
  [[nodiscard]] std::string write(Block const &block);
  // Starts a capture segment at the sample about to be written.
  void add_capture(device::Frame const &frame, bool gap);
  [[nodiscard]] bool write_meta(bool complete);

  Setup setup;
  RecorderOptions options;
  Report report;

  mutable std::mutex mutex; // guards queue, queued_bytes, stop_reason and state
  std::condition_variable condition;
  std::deque<Block> queue;
  std::size_t queued_bytes = 0;
  std::string stop_reason;
  RecordStatus state;

  // The writer thread's own.
  std::ofstream data;
  nlohmann::json captures = nlohmann::json::array();
  bool meta_stale = false;
  double first_rate = 0;
  double rate = 0;
  double center = 0;
  std::uint64_t samples = 0;                    // per channel
  std::vector<std::complex<float>> interleaved; // one frame's channels as the file holds them
  std::uint64_t lost = 0;                       // samples the stream had and the file has not
  double seconds = 0;
  std::uint64_t gaps = 0;
  std::uint64_t last_sequence = 0;
  std::uint64_t settings_sequence = 0;
  double next_x = 0; // where the next block starts in stream time when nothing is lost

  std::jthread writer;
};

} // namespace rfbench::server

#endif
