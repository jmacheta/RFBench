#ifndef RFBENCH_SECURITY_HPP
#define RFBENCH_SECURITY_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Tokens with their roles, and the engine's TLS certificate. Hashing and certificates need OpenSSL: in a build without it,
// has_tls() is false and those functions throw std::runtime_error.

namespace rfbench {

// A token of the token store, which keeps only its hash.
struct StoredToken {
  std::string label;  // names the token in the logs and for revoking it
  std::string role;   // operator, script or agent
  std::string sha256; // of the token, lowercase hexadecimal
};

/**
 * Tells whether this build has OpenSSL, for TLS, the certificate and the token store.
 *
 * @return whether it has
 */
[[nodiscard]] bool has_tls() noexcept;

/**
 * Makes a token.
 *
 * @return 256 random bits as lowercase hexadecimal
 */
[[nodiscard]] std::string make_token();

/**
 * Compares two secrets in a time that does not depend on where they differ.
 *
 * @param given the secret a client presented
 * @param expected the secret it must match
 *
 * @return whether they are equal
 */
[[nodiscard]] bool is_same_secret(std::string_view given, std::string_view expected) noexcept;

/**
 * Hashes data with SHA-256.
 *
 * @param data the data
 *
 * @return the hash as lowercase hexadecimal
 *
 * @throws std::runtime_error without OpenSSL
 */
[[nodiscard]] std::string sha256_hex(std::string_view data);

/**
 * Tells whether a role exists.
 *
 * @param role the name
 *
 * @return whether it is operator, script or agent
 */
[[nodiscard]] bool is_role(std::string_view role) noexcept;

/**
 * Writes a file that only the user may read, through a temporary file so that it never appears half written; its directory
 * becomes accessible to the user only.
 *
 * @param file the file
 * @param content its content
 *
 * @throws std::filesystem::filesystem_error or std::runtime_error when it cannot be written
 */
void write_private_file(std::filesystem::path const &file, std::string_view content);

/**
 * Reads the token store.
 *
 * @param file the store, a JSON file
 *
 * @return the tokens, none when the file does not exist
 *
 * @throws std::runtime_error when the file is malformed or others than the user may change it
 */
[[nodiscard]] std::vector<StoredToken> read_tokens(std::filesystem::path const &file);

/**
 * Adds a token to the store.
 *
 * @param file the store, created when it does not exist
 * @param role the token's role
 * @param label its label: 1 to 64 letters, digits, `.`, `_` or `-`, unique in the store; empty picks `<role>-<n>`
 *
 * @return the token, which the store does not keep
 *
 * @throws std::invalid_argument for an unknown role, or a label that is malformed or taken
 * @throws std::runtime_error when the store cannot be read or written, or without OpenSSL
 */
[[nodiscard]] std::string add_token(std::filesystem::path const &file, std::string_view role, std::string label);

/**
 * Removes a token from the store.
 *
 * @param file the store
 * @param label the token's label
 *
 * @return whether the store had it
 *
 * @throws std::runtime_error when the store cannot be read or written
 */
[[nodiscard]] bool revoke_token(std::filesystem::path const &file, std::string_view label);

/**
 * Finds the stored token that a client presented.
 *
 * @param file the store
 * @param token the token
 *
 * @return its entry, or nothing when the store does not have it
 *
 * @throws std::runtime_error when the store cannot be read, or without OpenSSL
 */
[[nodiscard]] std::optional<StoredToken> find_token(std::filesystem::path const &file, std::string_view token);

/**
 * Tells whether an address is a loopback address, where the engine listens without TLS.
 *
 * @param address the text
 *
 * @return whether it is an IP address of the loopback interface
 */
[[nodiscard]] bool is_loopback_address(std::string const &address);

/**
 * Names the host that clients on this machine reach a listening address at.
 *
 * @param address the IP address the engine listens on
 *
 * @return the address, a loopback address for 0.0.0.0 and ::, an IPv6 address in brackets
 */
[[nodiscard]] std::string local_host(std::string const &address);

/**
 * Names this machine.
 *
 * @return its host name
 */
[[nodiscard]] std::string host_name();

/**
 * Makes a self-signed certificate with an ECDSA P-256 key, valid for ten years, unless both files exist already.
 *
 * @param certificate the certificate's PEM file
 * @param key the private key's PEM file, readable by the user only
 * @param names host names and IP addresses for its subject alternative names besides localhost, the loopback addresses and
 * the host name, also with .local; 0.0.0.0 and :: are left out
 *
 * @return the certificate's SHA-256 fingerprint
 *
 * @throws std::runtime_error when only one of the files exists, or they cannot be read or written, or without OpenSSL
 */
[[nodiscard]] std::string ensure_certificate(std::filesystem::path const &certificate, std::filesystem::path const &key,
                                             std::vector<std::string> const &names);

/**
 * Computes a certificate's fingerprint.
 *
 * @param certificate the certificate's PEM file
 *
 * @return the SHA-256 hash of its DER form as lowercase hexadecimal
 *
 * @throws std::runtime_error when it cannot be read, or without OpenSSL
 */
[[nodiscard]] std::string certificate_fingerprint(std::filesystem::path const &certificate);

} // namespace rfbench

#endif
