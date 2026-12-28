#include <array>
#include <cerrno>
#include <complex>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <dlfcn.h>
#include <gtest/gtest.h>

#include "iio_access.hpp"

namespace {

using rfbench::plugins::soapy::IioAccess;
using Sample = std::complex<float>;

class SoapyIio : public ::testing::Test {
protected:
  void SetUp() override {
    library = dlopen(RFBENCH_UT_FAKE_IIO, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr);
    access = IioAccess::open("ip:fake");
    ASSERT_TRUE(access.has_value());
  }
  void TearDown() override {
    access.reset();
    dlclose(library); // forgets what the fake counted
  }

  template <class Function> Function *function(char const *name) const {
    return reinterpret_cast<Function *>(dlsym(library, name)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }

  void *library = nullptr;
  std::optional<IioAccess> access;
};

TEST_F(SoapyIio, NoContextIsNoAccess) { EXPECT_FALSE(IioAccess::open("ip:elsewhere").has_value()); }

TEST_F(SoapyIio, BothReceiversComeApartAcrossTheBuffers) {
  auto const stream = access->stream(false, {0, 1});
  ASSERT_NE(stream, nullptr);
  EXPECT_FALSE(stream->running());
  std::array<std::vector<Sample>, 2> got{std::vector<Sample>(8), std::vector<Sample>(8)};
  std::array<void *, 2> const into{got[0].data(), got[1].data()};
  EXPECT_EQ(stream->read(into.data(), 8, false), -EPIPE);
  ASSERT_TRUE(stream->start(5));
  EXPECT_TRUE(stream->running());
  // A sample is I and Q of the first, then of the second receiver, counted up.
  int next = 0;
  for(std::size_t const expected : {3U, 2U, 3U}) { // the end of a buffer ends a read
    ASSERT_EQ(stream->read(into.data(), 3, false), static_cast<long>(expected));
    for(std::size_t index = 0; index < expected; ++index) {
      for(auto const &channel : got) {
        EXPECT_EQ(channel[index] * 2048.0F, (Sample{static_cast<float>(next), static_cast<float>(next + 1)}));
        next += 2;
      }
    }
    EXPECT_EQ(got[0][expected] * 2048.0F, expected == 2 ? (Sample{8, 9}) : Sample{}) << "written past the count";
  }
  stream->stop();
  EXPECT_FALSE(stream->running());
  EXPECT_FALSE(function<bool()>("fake_iio_open")());
}

TEST_F(SoapyIio, TheSecondReceiverAloneInIntegers) {
  auto const stream = access->stream(false, {1});
  ASSERT_TRUE(stream->start(4));
  std::vector<std::int16_t> got(8);
  std::array<void *, 1> const into{got.data()};
  ASSERT_EQ(stream->read(into.data(), 9, true), 4);
  EXPECT_EQ(got, (std::vector<std::int16_t>{0, 1, 2, 3, 4, 5, 6, 7}));
}

TEST_F(SoapyIio, AFullBufferIsSentWithBothTransmittersInIt) {
  auto const stream = access->stream(true, {0, 1});
  ASSERT_NE(stream, nullptr);
  std::vector<Sample> const first{{1, -1}, {0.5F, 0}, {2, -2}};
  std::vector<Sample> const second{{0, 0.25F}, {0, 0}, {0, 1}};
  std::array<void const *, 2> const from{first.data(), second.data()};
  EXPECT_EQ(stream->write(from.data(), 3), -EPIPE);
  ASSERT_TRUE(stream->start(4));
  auto const &pushed = *function<std::vector<std::int16_t> const *()>("fake_iio_pushed")();
  ASSERT_EQ(stream->write(from.data(), 3), 3);
  EXPECT_TRUE(pushed.empty());
  ASSERT_EQ(stream->write(from.data(), 3), 1);
  EXPECT_EQ(pushed, (std::vector<std::int16_t>{32752, -32752, 0, 8188, 16376, 0, 0, 0, 32752, -32752, 0, 32752, 32752, -32752, 0, 8188}));
}

} // namespace
