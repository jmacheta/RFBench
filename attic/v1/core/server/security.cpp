#include "rfbench/security.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <random>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <nlohmann/json.hpp>

#ifdef RFBENCH_TLS
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#endif

namespace rfbench {

namespace {

constexpr std::size_t token_bytes = 32;
constexpr std::size_t longest_label = 64;
constexpr std::array<std::string_view, 3> roles{"operator", "script", "agent"};

/**
 * Writes bytes as hexadecimal.
 *
 * @param bytes the bytes
 *
 * @return two lowercase digits per byte
 */
[[nodiscard]] std::string hex(std::span<unsigned char const> bytes) {
  std::string text;
  for(unsigned char const byte : bytes) {
    text += std::format("{:02x}", byte);
  }
  return text;
}

/**
 * Tells whether a character is an ASCII letter or digit.
 *
 * @param letter the character
 *
 * @return whether it is
 */
[[nodiscard]] bool is_alphanumeric(char letter) {
  return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9');
}

/**
 * Tells whether a token label is well formed.
 *
 * @param label the label
 *
 * @return whether it has 1 to 64 letters, digits, `.`, `_` or `-`
 */
[[nodiscard]] bool is_label(std::string_view label) {
  auto const allowed = [](char letter) { return is_alphanumeric(letter) || letter == '.' || letter == '_' || letter == '-'; };
  return !label.empty() && label.size() <= longest_label && std::ranges::all_of(label, allowed);
}

/**
 * Writes the token store.
 *
 * @param file the store
 * @param tokens its tokens
 */
void write_tokens(std::filesystem::path const &file, std::vector<StoredToken> const &tokens) {
  nlohmann::ordered_json list = nlohmann::ordered_json::array();
  for(StoredToken const &token : tokens) {
    list.push_back({{"label", token.label}, {"role", token.role}, {"sha256", token.sha256}});
  }
  write_private_file(file, nlohmann::ordered_json{{"tokens", std::move(list)}}.dump(2) + "\n");
}

#ifdef RFBENCH_TLS

template <class T, auto Free> using Owned = std::unique_ptr<T, decltype([](T *pointer) { Free(pointer); })>;

/**
 * Turns OpenSSL's last error into an exception.
 *
 * @param what the step that failed
 *
 * @return the exception to throw
 */
[[nodiscard]] std::runtime_error openssl_error(std::string_view what) {
  std::array<char, 256> text{};
  ERR_error_string_n(ERR_get_error(), text.data(), text.size());
  return std::runtime_error{std::format("{}: {}", what, text.data())};
}

/**
 * Reads a PEM certificate.
 *
 * @param file the file
 *
 * @return the certificate
 */
[[nodiscard]] Owned<X509, X509_free> read_certificate(std::filesystem::path const &file) {
  Owned<BIO, BIO_free_all> const bio{BIO_new_file(file.c_str(), "r")};
  Owned<X509, X509_free> certificate{bio == nullptr ? nullptr : PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr)};
  if(certificate == nullptr) {
    throw openssl_error("cannot read the certificate " + file.string());
  }
  return certificate;
}

/**
 * Adds an X.509 v3 extension.
 *
 * @param certificate the certificate, its own issuer
 * @param nid the extension
 * @param value its value in OpenSSL's configuration syntax
 */
void add_extension(X509 *certificate, int nid, std::string const &value) {
  X509V3_CTX context{};
  X509V3_set_ctx_nodb(&context);
  X509V3_set_ctx(&context, certificate, certificate, nullptr, nullptr, 0);
  Owned<X509_EXTENSION, X509_EXTENSION_free> const extension{X509V3_EXT_conf_nid(nullptr, &context, nid, value.c_str())};
  if(extension == nullptr || X509_add_ext(certificate, extension.get(), -1) != 1) {
    throw openssl_error("cannot add the extension " + value);
  }
}

/**
 * Writes a PEM object to a string.
 *
 * @param write writes it to a memory BIO
 *
 * @return the text
 */
template <class Write> [[nodiscard]] std::string pem(Write write) {
  Owned<BIO, BIO_free_all> const bio{BIO_new(BIO_s_mem())};
  if(bio == nullptr || write(bio.get()) != 1) {
    throw openssl_error("cannot write PEM");
  }
  char *data = nullptr;
  long const size = BIO_get_mem_data(bio.get(), &data); // NOLINT(cppcoreguidelines-pro-type-cstyle-cast): OpenSSL's macro
  return {data, static_cast<std::size_t>(size)};
}

#endif

} // namespace

bool has_tls() noexcept {
#ifdef RFBENCH_TLS
  return true;
#else
  return false;
#endif
}

std::string make_token() {
  std::array<unsigned char, token_bytes> bytes{};
#ifdef RFBENCH_TLS
  if(RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) {
    throw openssl_error("cannot make random bytes");
  }
#else
  std::random_device random;
  std::ranges::generate(bytes, [&] { return static_cast<unsigned char>(random()); });
#endif
  return hex(bytes);
}

bool is_same_secret(std::string_view given, std::string_view expected) noexcept {
  if(given.size() != expected.size()) {
    return false;
  }
  unsigned difference = 0;
  for(std::size_t index = 0; index < given.size(); ++index) {
    difference |= static_cast<unsigned>(static_cast<unsigned char>(given[index]) ^ static_cast<unsigned char>(expected[index]));
  }
  return difference == 0;
}

std::string sha256_hex(std::string_view data) {
#ifdef RFBENCH_TLS
  std::array<unsigned char, EVP_MAX_MD_SIZE> hash{};
  unsigned size = 0;
  if(EVP_Digest(data.data(), data.size(), hash.data(), &size, EVP_sha256(), nullptr) != 1) {
    throw openssl_error("cannot hash");
  }
  return hex(std::span{hash}.first(size));
#else
  std::ignore = data;
  throw std::runtime_error{"this rfb is built without OpenSSL, which tokens and TLS need"};
#endif
}

bool is_role(std::string_view role) noexcept { return std::ranges::contains(roles, role); }

void write_private_file(std::filesystem::path const &file, std::string_view content) {
  using std::filesystem::perms;
  std::filesystem::create_directories(file.parent_path());
  std::filesystem::permissions(file.parent_path(), perms::owner_all);
  std::filesystem::path temporary = file;
  temporary += ".tmp";
  {
    std::ofstream out{temporary, std::ios::binary};
    std::filesystem::permissions(temporary, perms::owner_read | perms::owner_write); // before the content goes in
    if(!(out << content).flush()) {
      throw std::runtime_error{"cannot write " + temporary.string()};
    }
  }
  std::filesystem::rename(temporary, file);
}

std::vector<StoredToken> read_tokens(std::filesystem::path const &file) {
  using std::filesystem::perms;
  std::error_code error;
  std::filesystem::file_status const status = std::filesystem::status(file, error);
  if(status.type() == std::filesystem::file_type::not_found) {
    return {};
  }
  if(error || (status.permissions() & (perms::group_write | perms::others_write)) != perms::none) {
    throw std::runtime_error{"the token store " + file.string() + " is unreadable or others than the user may change it"};
  }
  std::ifstream in{file};
  nlohmann::json const store = nlohmann::json::parse(in, nullptr, false);
  if(store.is_discarded() || !store.contains("tokens") || !store["tokens"].is_array()) {
    throw std::runtime_error{"the token store " + file.string() + " is malformed"};
  }
  std::vector<StoredToken> tokens;
  try {
    for(nlohmann::json const &token : store["tokens"]) {
      tokens.push_back({.label = token.at("label"), .role = token.at("role"), .sha256 = token.at("sha256")});
    }
  } catch(nlohmann::json::exception const &) {
    throw std::runtime_error{"the token store " + file.string() + " is malformed"};
  }
  return tokens;
}

std::string add_token(std::filesystem::path const &file, std::string_view role, std::string label) {
  if(!is_role(role)) {
    throw std::invalid_argument{std::format("'{}' is no role: operator, script or agent", role)};
  }
  std::vector<StoredToken> tokens = read_tokens(file);
  auto const is_taken = [&](std::string_view name) { return std::ranges::contains(tokens, name, &StoredToken::label); };
  for(std::size_t number = 1; label.empty(); ++number) {
    if(std::string const name = std::format("{}-{}", role, number); !is_taken(name)) {
      label = name;
    }
  }
  if(!is_label(label)) {
    throw std::invalid_argument{"a label has 1 to 64 letters, digits, '.', '_' or '-'"};
  }
  if(is_taken(label)) {
    throw std::invalid_argument{"the label " + label + " is taken"};
  }
  std::string token = make_token();
  tokens.push_back({.label = std::move(label), .role = std::string{role}, .sha256 = sha256_hex(token)});
  write_tokens(file, tokens);
  return token;
}

bool revoke_token(std::filesystem::path const &file, std::string_view label) {
  std::vector<StoredToken> tokens = read_tokens(file);
  if(std::erase_if(tokens, [&](StoredToken const &token) { return token.label == label; }) == 0) {
    return false;
  }
  write_tokens(file, tokens);
  return true;
}

std::optional<StoredToken> find_token(std::filesystem::path const &file, std::string_view token) {
  std::vector<StoredToken> const tokens = read_tokens(file);
  if(tokens.empty()) {
    return std::nullopt;
  }
  std::string const hash = sha256_hex(token);
  std::optional<StoredToken> found;
  for(StoredToken const &stored : tokens) {
    if(is_same_secret(hash, stored.sha256) && is_role(stored.role)) {
      found = stored;
    }
  }
  return found;
}

bool is_loopback_address(std::string const &address) {
  boost::system::error_code error;
  auto const parsed = boost::asio::ip::make_address(address, error);
  return !error && parsed.is_loopback();
}

std::string local_host(std::string const &address) {
  boost::system::error_code error;
  auto parsed = boost::asio::ip::make_address(address, error);
  if(error) {
    return address;
  }
  if(parsed.is_unspecified()) {
    parsed = parsed.is_v6() ? boost::asio::ip::address{boost::asio::ip::address_v6::loopback()} : boost::asio::ip::address_v4::loopback();
  }
  return parsed.is_v6() ? "[" + parsed.to_string() + "]" : parsed.to_string();
}

std::string host_name() { return boost::asio::ip::host_name(); }

std::string ensure_certificate(std::filesystem::path const &certificate, std::filesystem::path const &key, std::vector<std::string> const &names) {
#ifdef RFBENCH_TLS
  bool const has_certificate = std::filesystem::exists(certificate);
  if(has_certificate != std::filesystem::exists(key)) {
    throw std::runtime_error{std::format("only one of {} and {} exists; remove it to make a new certificate", certificate.string(), key.string())};
  }
  if(has_certificate) {
    return certificate_fingerprint(certificate);
  }
  Owned<EVP_PKEY, EVP_PKEY_free> const private_key{EVP_EC_gen("P-256")};
  Owned<X509, X509_free> const made{X509_new()};
  Owned<BIGNUM, BN_free> const serial{BN_new()};
  constexpr int serial_bits = 127; // positive and at most 20 bytes, as RFC 5280 wants
  constexpr long validity_days = 3650;
  if(private_key == nullptr || made == nullptr || serial == nullptr || BN_rand(serial.get(), serial_bits, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) != 1 ||
     BN_to_ASN1_INTEGER(serial.get(), X509_get_serialNumber(made.get())) == nullptr || X509_set_version(made.get(), X509_VERSION_3) != 1 ||
     X509_gmtime_adj(X509_getm_notBefore(made.get()), 0) == nullptr ||
     X509_time_adj_ex(X509_getm_notAfter(made.get()), validity_days, 0, nullptr) == nullptr || X509_set_pubkey(made.get(), private_key.get()) != 1) {
    throw openssl_error("cannot make the certificate");
  }
  X509_NAME *const subject = X509_get_subject_name(made.get());
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes the name as bytes
  auto const *const common_name = reinterpret_cast<unsigned char const *>("RFBench engine");
  if(X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_UTF8, common_name, -1, -1, 0) != 1 || X509_set_issuer_name(made.get(), subject) != 1) {
    throw openssl_error("cannot name the certificate");
  }
  std::vector<std::string> all_names{"localhost", "127.0.0.1", "::1", host_name(), host_name() + ".local"};
  all_names.insert(all_names.end(), names.begin(), names.end());
  std::string alternative_names;
  for(std::string const &name : all_names) {
    boost::system::error_code not_an_address;
    if(boost::asio::ip::make_address(name, not_an_address).is_unspecified() && !not_an_address) {
      continue;
    }
    bool const is_host_name =
        !name.empty() && std::ranges::all_of(name, [](char letter) { return is_alphanumeric(letter) || letter == '.' || letter == '-'; });
    if(!not_an_address || is_host_name) {
      alternative_names += std::format("{}{}:{}", alternative_names.empty() ? "" : ",", not_an_address ? "DNS" : "IP", name);
    }
  }
  add_extension(made.get(), NID_basic_constraints, "critical,CA:FALSE");
  add_extension(made.get(), NID_key_usage, "critical,digitalSignature");
  add_extension(made.get(), NID_ext_key_usage, "serverAuth");
  add_extension(made.get(), NID_subject_key_identifier, "hash");
  if(!alternative_names.empty()) {
    add_extension(made.get(), NID_subject_alt_name, alternative_names);
  }
  if(X509_sign(made.get(), private_key.get(), EVP_sha256()) == 0) {
    throw openssl_error("cannot sign the certificate");
  }
  write_private_file(key, pem([&](BIO *bio) { return PEM_write_bio_PrivateKey(bio, private_key.get(), nullptr, nullptr, 0, nullptr, nullptr); }));
  write_private_file(certificate, pem([&](BIO *bio) { return PEM_write_bio_X509(bio, made.get()); }));
  return certificate_fingerprint(certificate);
#else
  std::ignore = certificate;
  std::ignore = key;
  std::ignore = names;
  throw std::runtime_error{"this rfb is built without OpenSSL, which TLS needs"};
#endif
}

std::string certificate_fingerprint(std::filesystem::path const &certificate) {
#ifdef RFBENCH_TLS
  std::array<unsigned char, EVP_MAX_MD_SIZE> hash{};
  unsigned size = 0;
  if(X509_digest(read_certificate(certificate).get(), EVP_sha256(), hash.data(), &size) != 1) {
    throw openssl_error("cannot hash the certificate");
  }
  return hex(std::span{hash}.first(size));
#else
  std::ignore = certificate;
  throw std::runtime_error{"this rfb is built without OpenSSL, which TLS needs"};
#endif
}

} // namespace rfbench
