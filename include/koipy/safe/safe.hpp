#pragma once

// Port of utils/src/safe/mod.rs: age (X25519 recipient, ASCII armor)
// decryption, Fernet decryption, the XOR helpers and sha256_32bytes.
// Crypto primitives come from OpenSSL 3.

#include <stdexcept>
#include <string>
#include <string_view>

namespace koipy::safe {

/// Byte strings are carried in std::string.
using Bytes = std::string;

class AgeError : public std::runtime_error {
public:
    enum class Kind { Format, Decrypt };
    AgeError(Kind kind, const std::string& message) : std::runtime_error(message), kind_(kind) {}
    Kind kind() const noexcept { return kind_; }

private:
    Kind kind_;
};

bool is_age_armored(std::string_view data);
bool is_age_binary(std::string_view data);

/// Decrypts age ASCII armor with `secret_key`; other data passes through.
Bytes decrypt_age_if_needed(std::string_view data, std::string_view secret_key);
Bytes decrypt_age_x25519(std::string_view data, std::string_view secret_key, bool armor_only);
/// Decodes an `AGE-SECRET-KEY-1...` Bech32 key into its 32 raw bytes.
Bytes decode_age_x25519_secret_key(std::string_view secret_key);

class FernetError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// Decrypts a Fernet token (no TTL check, like upstream).
Bytes fernet_decrypt(std::string_view token, std::string_view key);

/// XORs `text` with the repeating `key`; empty key → empty output.
Bytes xor_text(std::string_view text, std::string_view key);
/// Decrypts the embedded XOR key (empty string on failure).
std::string gen_xor_key();
/// First 32 hex characters of SHA-256(data).
std::string sha256_32bytes(std::string_view data);

}  // namespace koipy::safe
