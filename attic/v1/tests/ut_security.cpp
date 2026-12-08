// The token store and the engine's certificate.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "rfbench/security.hpp"

namespace {

using std::filesystem::perms;

// An empty directory of the test, removed afterwards.
class SecurityTest : public testing::Test {
protected:
  SecurityTest() { std::filesystem::remove_all(directory); }

  ~SecurityTest() override {
    std::error_code ignored;
    std::ignore = std::filesystem::remove_all(directory, ignored); // a directory left behind is harmless
  }

  SecurityTest(SecurityTest const &) = delete;
  SecurityTest &operator=(SecurityTest const &) = delete;
  SecurityTest(SecurityTest &&) = delete;
  SecurityTest &operator=(SecurityTest &&) = delete;

  std::filesystem::path directory = std::filesystem::path{testing::TempDir()} / ("rfbench_security_" + std::to_string(getpid()));
  std::filesystem::path store = directory / "config" / "tokens.json";
};

// Reads a PEM certificate.
std::unique_ptr<X509, decltype(&X509_free)> read_certificate(std::filesystem::path const &file) {
  auto const close = [](FILE *file) { std::ignore = std::fclose(file); }; // a failed close of a file read changes nothing
  std::unique_ptr<FILE, decltype(close)> const in{std::fopen(file.c_str(), "r"), close};
  return {in == nullptr ? nullptr : PEM_read_X509(in.get(), nullptr, nullptr, nullptr), &X509_free};
}

TEST(Security, HashesWithSha256) {
  EXPECT_EQ(rfbench::sha256_hex("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(rfbench::sha256_hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(Security, ComparesSecrets) {
  EXPECT_TRUE(rfbench::is_same_secret("abc", "abc"));
  EXPECT_TRUE(rfbench::is_same_secret("", ""));
  EXPECT_FALSE(rfbench::is_same_secret("abc", "abd"));
  EXPECT_FALSE(rfbench::is_same_secret("xbc", "abc"));
  EXPECT_FALSE(rfbench::is_same_secret("abc", "abcd"));
  EXPECT_FALSE(rfbench::is_same_secret("", "a"));
}

TEST(Security, MakesTokensOf256RandomBits) {
  std::set<std::string> tokens;
  for(int count = 0; count < 100; ++count) {
    std::string const token = rfbench::make_token();
    EXPECT_EQ(token.size(), 64U);
    EXPECT_EQ(token.find_first_not_of("0123456789abcdef"), std::string::npos);
    tokens.insert(token);
  }
  EXPECT_EQ(tokens.size(), 100U);
}

TEST_F(SecurityTest, StoresTokensHashedInAFileOnlyTheUserReads) {
  std::string const script = rfbench::add_token(store, "script", "laptop");
  std::string const agent = rfbench::add_token(store, "agent", "");
  EXPECT_EQ(std::filesystem::status(store).permissions() & perms::all, perms::owner_read | perms::owner_write);
  EXPECT_EQ(std::filesystem::status(store.parent_path()).permissions() & perms::all, perms::owner_all);
  std::ifstream in{store};
  std::string const content{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
  EXPECT_EQ(content.find(script), std::string::npos);
  EXPECT_NE(content.find(rfbench::sha256_hex(script)), std::string::npos);
  auto const tokens = rfbench::read_tokens(store);
  ASSERT_EQ(tokens.size(), 2U);
  EXPECT_EQ(tokens[0].label, "laptop");
  EXPECT_EQ(tokens[0].role, "script");
  EXPECT_EQ(tokens[1].label, "agent-1");
  EXPECT_EQ(tokens[1].role, "agent");
  EXPECT_EQ(rfbench::find_token(store, script)->label, "laptop");
  EXPECT_EQ(rfbench::find_token(store, agent)->role, "agent");
  EXPECT_FALSE(rfbench::find_token(store, rfbench::make_token()).has_value());
  EXPECT_FALSE(rfbench::find_token(store, tokens[0].sha256).has_value());
}

TEST_F(SecurityTest, RevokesATokenByItsLabel) {
  std::string const script = rfbench::add_token(store, "script", "laptop");
  std::string const other = rfbench::add_token(store, "operator", "desk");
  EXPECT_TRUE(rfbench::revoke_token(store, "laptop"));
  EXPECT_FALSE(rfbench::revoke_token(store, "laptop"));
  EXPECT_FALSE(rfbench::find_token(store, script).has_value());
  EXPECT_EQ(rfbench::find_token(store, other)->role, "operator");
  EXPECT_EQ(rfbench::add_token(store, "script", "").size(), 64U);
  EXPECT_EQ(rfbench::read_tokens(store).back().label, "script-1");
}

TEST_F(SecurityTest, RefusesBadRolesAndLabels) {
  std::ignore = rfbench::add_token(store, "script", "laptop");
  EXPECT_THROW(std::ignore = rfbench::add_token(store, "admin", ""), std::invalid_argument);
  EXPECT_THROW(std::ignore = rfbench::add_token(store, "script", "laptop"), std::invalid_argument);
  for(std::string const &label : std::vector<std::string>{"two words", "new\nline", std::string(65, 'x'), "slash/"}) {
    EXPECT_THROW(std::ignore = rfbench::add_token(store, "script", label), std::invalid_argument) << label;
  }
  EXPECT_EQ(rfbench::read_tokens(store).size(), 1U);
}

TEST_F(SecurityTest, RefusesAStoreThatOthersMayChangeOrThatIsMalformed) {
  EXPECT_TRUE(rfbench::read_tokens(store).empty()) << "no store has no tokens";
  std::ignore = rfbench::add_token(store, "script", "laptop");
  std::filesystem::permissions(store, perms::group_write, std::filesystem::perm_options::add);
  EXPECT_THROW(std::ignore = rfbench::read_tokens(store), std::runtime_error);
  std::filesystem::permissions(store, perms::owner_read | perms::owner_write);
  std::ofstream{store} << R"({"tokens":[{"label":"x"}]})";
  EXPECT_THROW(std::ignore = rfbench::read_tokens(store), std::runtime_error);
  std::ofstream{store} << "not json";
  EXPECT_THROW(std::ignore = rfbench::find_token(store, "x"), std::runtime_error);
}

TEST_F(SecurityTest, MakesACertificateOnceWithItsFingerprint) {
  std::filesystem::path const certificate = directory / "certificate.pem";
  std::filesystem::path const key = directory / "key.pem";
  std::string const fingerprint = rfbench::ensure_certificate(certificate, key, {"192.168.1.20", "0.0.0.0", "bench.example", "bad,name"});
  EXPECT_EQ(std::filesystem::status(key).permissions() & perms::all, perms::owner_read | perms::owner_write);
  EXPECT_EQ(rfbench::ensure_certificate(certificate, key, {}), fingerprint) << "the second start keeps the certificate";
  EXPECT_EQ(rfbench::certificate_fingerprint(certificate), fingerprint);

  auto const parsed = read_certificate(certificate);
  ASSERT_NE(parsed, nullptr);
  unsigned char *der = nullptr;
  int const size = i2d_X509(parsed.get(), &der);
  ASSERT_GT(size, 0);
  EXPECT_EQ(rfbench::sha256_hex({reinterpret_cast<char const *>(der), static_cast<std::size_t>(size)}),
            fingerprint); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): DER bytes
  OPENSSL_free(der);
  EVP_PKEY *const public_key = X509_get0_pubkey(parsed.get());
  EXPECT_EQ(EVP_PKEY_get_bits(public_key), 256);
  EXPECT_TRUE(EVP_PKEY_is_a(public_key, "EC"));
  EXPECT_EQ(X509_check_ip_asc(parsed.get(), "192.168.1.20", 0), 1);
  EXPECT_EQ(X509_check_ip_asc(parsed.get(), "127.0.0.1", 0), 1);
  EXPECT_EQ(X509_check_ip_asc(parsed.get(), "::1", 0), 1);
  EXPECT_EQ(X509_check_ip_asc(parsed.get(), "0.0.0.0", 0), 0);
  EXPECT_EQ(X509_check_host(parsed.get(), "bench.example", 0, 0, nullptr), 1);
  EXPECT_EQ(X509_check_host(parsed.get(), "localhost", 0, 0, nullptr), 1);
  EXPECT_EQ(X509_check_host(parsed.get(), rfbench::host_name().c_str(), 0, 0, nullptr), 1);
  EXPECT_EQ(X509_check_host(parsed.get(), (rfbench::host_name() + ".local").c_str(), 0, 0, nullptr), 1);
  EXPECT_GT(X509_cmp_time(X509_get0_notAfter(parsed.get()), nullptr), 0);
  EXPECT_EQ(X509_check_purpose(parsed.get(), X509_PURPOSE_SSL_SERVER, 0), 1);
}

TEST_F(SecurityTest, RefusesACertificateWithoutItsKey) {
  std::filesystem::path const certificate = directory / "certificate.pem";
  std::filesystem::path const key = directory / "key.pem";
  std::ignore = rfbench::ensure_certificate(certificate, key, {});
  std::filesystem::remove(key);
  EXPECT_THROW(std::ignore = rfbench::ensure_certificate(certificate, key, {}), std::runtime_error);
}

TEST(Security, TellsLoopbackAddressesAndTheirLocalHost) {
  EXPECT_TRUE(rfbench::is_loopback_address("127.0.0.1"));
  EXPECT_TRUE(rfbench::is_loopback_address("::1"));
  EXPECT_FALSE(rfbench::is_loopback_address("0.0.0.0"));
  EXPECT_FALSE(rfbench::is_loopback_address("localhost"));
  EXPECT_EQ(rfbench::local_host("0.0.0.0"), "127.0.0.1");
  EXPECT_EQ(rfbench::local_host("::"), "[::1]");
  EXPECT_EQ(rfbench::local_host("192.168.1.20"), "192.168.1.20");
  EXPECT_EQ(rfbench::local_host("fe80::1"), "[fe80::1]");
}

} // namespace
