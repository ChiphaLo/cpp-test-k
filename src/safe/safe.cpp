#include "koipy/safe/safe.hpp"

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "koipy/strutil.hpp"

namespace koipy::safe {

namespace {

constexpr std::string_view AGE_ARMOR_BEGIN = "-----BEGIN AGE ENCRYPTED FILE-----";
constexpr std::string_view AGE_ARMOR_END = "-----END AGE ENCRYPTED FILE-----";
constexpr std::string_view AGE_BINARY_HEADER = "age-encryption.org/v1\n";
constexpr std::string_view AGE_X25519_SECRET_HRP = "age-secret-key-";
constexpr std::string_view AGE_X25519_INFO = "age-encryption.org/v1/X25519";
constexpr std::string_view AGE_HEADER_INFO = "header";
constexpr std::string_view AGE_PAYLOAD_INFO = "payload";
constexpr std::size_t CHUNK_SIZE = 64 * 1024;
constexpr std::size_t CHUNK_TAG_SIZE = 16;
constexpr std::size_t PAYLOAD_NONCE_SIZE = 16;
constexpr std::size_t FILE_KEY_SIZE = 16;
constexpr std::size_t WRAPPED_FILE_KEY_SIZE = FILE_KEY_SIZE + CHUNK_TAG_SIZE;
constexpr std::string_view BASE64_HEADER_CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::string_view BECH32_CHARSET = "qpzry9x8gf2tvdw0s3jn54khce6mua7l";

[[noreturn]] void fmt_error(const std::string& msg) { throw AgeError(AgeError::Kind::Format, msg); }
[[noreturn]] void dec_error(const std::string& msg) { throw AgeError(AgeError::Kind::Decrypt, msg); }

bool is_ascii_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\x0c' || c == '\r'; }

std::string_view strip_ascii_ws(std::string_view s) {
    std::size_t start = 0;
    while (start < s.size() && is_ascii_ws(s[start])) ++start;
    std::size_t end = s.size();
    while (end > start && is_ascii_ws(s[end - 1])) --end;
    return s.substr(start, end - start);
}

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

bool is_ascii(std::string_view s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return false;
    }
    return true;
}

std::vector<std::string_view> splitlines(std::string_view data) {
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < data.size()) {
        if (data[i] == '\n') {
            lines.push_back(data.substr(start, i - start));
            start = ++i;
        } else if (data[i] == '\r') {
            lines.push_back(data.substr(start, i - start));
            ++i;
            if (i < data.size() && data[i] == '\n') ++i;
            start = i;
        } else {
            ++i;
        }
    }
    if (start < data.size()) lines.push_back(data.substr(start));
    return lines;
}

const unsigned char* u8(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }

Bytes hkdf_sha256(std::string_view ikm, std::string_view salt, std::string_view info) {
    std::unique_ptr<EVP_KDF, decltype(&EVP_KDF_free)> kdf(EVP_KDF_fetch(nullptr, "HKDF", nullptr), &EVP_KDF_free);
    std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> ctx(EVP_KDF_CTX_new(kdf.get()), &EVP_KDF_CTX_free);
    Bytes out(32, '\0');
    if (!ctx) return out;
    std::string digest = "SHA256";
    // An empty salt is legal for HKDF; OpenSSL needs a non-null pointer.
    static const char kEmpty[1] = {0};
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest.data(), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<char*>(ikm.empty() ? kEmpty : ikm.data()),
                                          ikm.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,
                                          const_cast<char*>(salt.empty() ? kEmpty : salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO,
                                          const_cast<char*>(info.empty() ? kEmpty : info.data()), info.size()),
        OSSL_PARAM_construct_end()};
    if (EVP_KDF_derive(ctx.get(), reinterpret_cast<unsigned char*>(out.data()), out.size(), params) != 1) {
        return Bytes(32, '\0');
    }
    return out;
}

Bytes hmac_sha256(std::string_view key, std::string_view data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), u8(data), data.size(), out, &len);
    return Bytes(reinterpret_cast<const char*>(out), len);
}

/// ChaCha20-Poly1305 open; `ciphertext` carries the 16-byte tag at its end.
std::optional<Bytes> chacha_open(std::string_view key, std::string_view nonce, std::string_view ciphertext) {
    if (ciphertext.size() < CHUNK_TAG_SIZE) return std::nullopt;
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    const std::size_t body = ciphertext.size() - CHUNK_TAG_SIZE;
    Bytes plain(body, '\0');
    int len = 0;
    if (EVP_DecryptInit_ex(ctx.get(), EVP_chacha20_poly1305(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, u8(key), u8(nonce)) != 1) {
        return std::nullopt;
    }
    if (body > 0 &&
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()), &len, u8(ciphertext),
                          static_cast<int>(body)) != 1) {
        return std::nullopt;
    }
    Bytes tag(ciphertext.substr(body));
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_AEAD_SET_TAG, static_cast<int>(tag.size()), tag.data()) != 1) {
        return std::nullopt;
    }
    int final_len = 0;
    if (EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()) + len, &final_len) != 1) {
        return std::nullopt;
    }
    return plain;
}

std::optional<std::pair<Bytes, Bytes>> x25519(std::string_view private_key, std::string_view peer_public) {
    using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    KeyPtr priv(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, u8(private_key), private_key.size()),
                &EVP_PKEY_free);
    KeyPtr peer(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, u8(peer_public), peer_public.size()),
                &EVP_PKEY_free);
    if (!priv || !peer) return std::nullopt;
    Bytes recipient(32, '\0');
    std::size_t pub_len = recipient.size();
    EVP_PKEY_get_raw_public_key(priv.get(), reinterpret_cast<unsigned char*>(recipient.data()), &pub_len);
    std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> ctx(EVP_PKEY_CTX_new(priv.get(), nullptr),
                                                                    &EVP_PKEY_CTX_free);
    Bytes shared(32, '\0');
    std::size_t shared_len = shared.size();
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), peer.get()) != 1 ||
        EVP_PKEY_derive(ctx.get(), reinterpret_cast<unsigned char*>(shared.data()), &shared_len) != 1) {
        // OpenSSL refuses an all-zero (low-order point) result outright.
        shared.assign(32, '\0');
    }
    return std::make_pair(std::move(shared), std::move(recipient));
}

Bytes decode_ascii_armor(std::string_view data) {
    auto lines = splitlines(strip_ascii_ws(data));
    if (lines.size() < 3) fmt_error("invalid age ASCII armor");
    if (lines.front() != AGE_ARMOR_BEGIN || lines.back() != AGE_ARMOR_END) {
        fmt_error("invalid age ASCII armor boundary");
    }
    const std::size_t body_count = lines.size() - 2;
    std::string encoded;
    for (std::size_t i = 0; i < body_count; ++i) {
        auto line = lines[i + 1];
        if (line.empty()) fmt_error("empty line in age ASCII armor body");
        if (line.size() > 64) fmt_error("overlong line in age ASCII armor body");
        if (i < body_count - 1 && line.size() != 64) fmt_error("short non-final line in age ASCII armor body");
        encoded += line;
    }
    auto decoded = base64_decode(encoded);
    if (!decoded) fmt_error("invalid age ASCII armor base64");
    if (base64_encode(*decoded) != encoded) fmt_error("non-canonical age ASCII armor base64");
    return *decoded;
}

Bytes base64_decode_unpadded(std::string_view value) {
    if (value.empty()) return {};
    if (value.find('=') != std::string_view::npos) fmt_error("padded base64 is not allowed in age header");
    if (value.size() % 4 == 1) fmt_error("invalid age header base64 length");
    for (char c : value) {
        if (BASE64_HEADER_CHARS.find(c) == std::string_view::npos) fmt_error("invalid age header base64 character");
    }
    std::string padded(value);
    if (value.size() % 4 != 0) padded.append(4 - value.size() % 4, '=');
    auto decoded = base64_decode(padded);
    if (!decoded) fmt_error("invalid age header base64");
    auto reencoded = base64_encode(*decoded);
    while (!reencoded.empty() && reencoded.back() == '=') reencoded.pop_back();
    if (reencoded != value) fmt_error("non-canonical age header base64");
    return *decoded;
}

struct Stanza {
    std::vector<std::string> args;
    Bytes body;
};

struct ParsedAgeFile {
    std::vector<Stanza> stanzas;
    Bytes header_mac;
    Bytes header_mac_input;
    Bytes payload;
};

std::pair<std::string_view, std::size_t> read_line(std::string_view data, std::size_t pos) {
    auto end = data.find('\n', pos);
    if (end == std::string_view::npos) fmt_error("unterminated age header");
    return {data.substr(pos, end + 1 - pos), end + 1};
}

std::string_view drop_last(std::string_view line) { return line.substr(0, line.empty() ? 0 : line.size() - 1); }

std::vector<std::string> parse_stanza_args(std::string_view line) {
    auto text = drop_last(line).substr(3);
    if (!is_valid_utf8(text) || !is_ascii(text)) fmt_error("non-ASCII age recipient stanza");
    auto args = split(text, " ");
    for (const auto& a : args) {
        if (a.empty()) fmt_error("invalid age recipient stanza arguments");
    }
    return args;
}

ParsedAgeFile parse_age_file(std::string_view data) {
    if (!starts_with(data, AGE_BINARY_HEADER)) fmt_error("unsupported age file header");
    std::size_t pos = AGE_BINARY_HEADER.size();
    std::vector<Stanza> stanzas;
    for (;;) {
        const std::size_t line_start = pos;
        auto [line, next_pos] = read_line(data, pos);
        pos = next_pos;
        if (starts_with(line, "-> ")) {
            Stanza stanza{parse_stanza_args(line), {}};
            std::string body_parts;
            for (;;) {
                auto [body_line, next] = read_line(data, pos);
                pos = next;
                auto encoded_line = drop_last(body_line);
                if (encoded_line.size() > 64) fmt_error("overlong recipient stanza body line");
                if (!is_ascii(encoded_line)) fmt_error("non-ASCII age recipient stanza body");
                body_parts += encoded_line;
                if (encoded_line.size() < 64) break;
            }
            stanza.body = base64_decode_unpadded(body_parts);
            stanzas.push_back(std::move(stanza));
            continue;
        }
        if (starts_with(line, "--- ")) {
            auto mac_part = drop_last(line).substr(4);
            if (!is_ascii(mac_part)) fmt_error("non-ASCII age header MAC");
            auto header_mac = base64_decode_unpadded(mac_part);
            if (header_mac.size() != 32) fmt_error("invalid age header MAC length");
            if (stanzas.empty()) fmt_error("age header has no recipient stanzas");
            return ParsedAgeFile{std::move(stanzas), std::move(header_mac), Bytes(data.substr(0, line_start + 3)),
                                 Bytes(data.substr(pos))};
        }
        fmt_error("invalid age header line");
    }
}

std::optional<Bytes> try_unwrap_x25519_stanza(const Stanza& stanza, std::string_view identity) {
    if (stanza.args.size() != 2) fmt_error("invalid age X25519 recipient stanza arguments");
    auto ephemeral = base64_decode_unpadded(stanza.args[1]);
    if (ephemeral.size() != 32) fmt_error("invalid age X25519 ephemeral share length");
    if (stanza.body.size() != WRAPPED_FILE_KEY_SIZE) fmt_error("invalid age X25519 recipient body length");
    auto result = x25519(identity, ephemeral);
    if (!result || result->first == Bytes(32, '\0')) dec_error("invalid age X25519 shared secret");
    const auto& [shared, recipient] = *result;
    auto wrap_key = hkdf_sha256(shared, ephemeral + recipient, AGE_X25519_INFO);
    return chacha_open(wrap_key, Bytes(12, '\0'), stanza.body);
}

bool verify_header_mac(std::string_view file_key, std::string_view input, std::string_view expected) {
    auto mac = hmac_sha256(hkdf_sha256(file_key, "", AGE_HEADER_INFO), input);
    return mac.size() == expected.size() && CRYPTO_memcmp(mac.data(), expected.data(), mac.size()) == 0;
}

Bytes unwrap_file_key(const ParsedAgeFile& parsed, std::string_view identity) {
    bool saw_x25519 = false;
    bool saw_mac_failure = false;
    for (const auto& stanza : parsed.stanzas) {
        if (stanza.args[0] != "X25519") continue;
        saw_x25519 = true;
        auto key = try_unwrap_x25519_stanza(stanza, identity);
        if (!key) continue;
        if (verify_header_mac(*key, parsed.header_mac_input, parsed.header_mac)) return *key;
        saw_mac_failure = true;
    }
    if (saw_mac_failure) dec_error("age header MAC verification failed");
    if (saw_x25519) dec_error("age X25519 recipient did not match the configured secretKey");
    dec_error("no age X25519 recipient stanza found");
}

Bytes decrypt_payload(std::string_view payload, std::string_view file_key) {
    if (payload.size() < PAYLOAD_NONCE_SIZE + CHUNK_TAG_SIZE) dec_error("age payload is too short");
    auto nonce_part = payload.substr(0, PAYLOAD_NONCE_SIZE);
    auto ciphertext = payload.substr(PAYLOAD_NONCE_SIZE);
    auto payload_key = hkdf_sha256(file_key, nonce_part, AGE_PAYLOAD_INFO);
    Bytes plaintext;
    std::size_t offset = 0;
    std::uint64_t counter = 0;
    while (offset < ciphertext.size()) {
        const std::size_t remaining = ciphertext.size() - offset;
        if (remaining < CHUNK_TAG_SIZE) dec_error("truncated age payload chunk");
        const bool is_final = remaining <= CHUNK_SIZE + CHUNK_TAG_SIZE;
        const std::size_t chunk_len = is_final ? remaining : CHUNK_SIZE + CHUNK_TAG_SIZE;
        Bytes nonce(12, '\0');
        for (int i = 0; i < 8; ++i) nonce[3 + i] = static_cast<char>((counter >> (56 - 8 * i)) & 0xff);
        nonce[11] = is_final ? '\x01' : '\x00';
        auto plain = chacha_open(payload_key, nonce, ciphertext.substr(offset, chunk_len));
        if (!plain) dec_error("age payload authentication failed");
        plaintext += *plain;
        offset += chunk_len;
        ++counter;
    }
    return plaintext;
}

std::vector<std::uint32_t> hrp_expand(std::string_view hrp) {
    std::vector<std::uint32_t> out;
    for (unsigned char c : hrp) out.push_back(c >> 5);
    out.push_back(0);
    for (unsigned char c : hrp) out.push_back(c & 31);
    return out;
}

std::uint32_t bech32_polymod(const std::vector<std::uint32_t>& values) {
    static constexpr std::uint32_t kGen[5] = {0x3b6a57b2, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3};
    std::uint32_t checksum = 1;
    for (auto value : values) {
        const std::uint32_t top = checksum >> 25;
        checksum = ((checksum & 0x1ffffff) << 5) ^ value;
        for (int i = 0; i < 5; ++i) {
            if ((top >> i) & 1) checksum ^= kGen[i];
        }
    }
    return checksum;
}

Bytes convert_bits(const std::uint32_t* data, std::size_t n, std::uint32_t from_bits, std::uint32_t to_bits) {
    std::uint32_t acc = 0;
    std::uint32_t bits = 0;
    Bytes ret;
    const std::uint32_t maxv = (1u << to_bits) - 1;
    const std::uint32_t max_acc = (1u << (from_bits + to_bits - 1)) - 1;
    for (std::size_t i = 0; i < n; ++i) {
        if (data[i] >= (1u << from_bits)) fmt_error("invalid Bech32 key data");
        acc = ((acc << from_bits) | data[i]) & max_acc;
        bits += from_bits;
        while (bits >= to_bits) {
            bits -= to_bits;
            ret.push_back(static_cast<char>((acc >> bits) & maxv));
        }
    }
    if (bits >= from_bits || ((acc << (to_bits - bits)) & maxv) != 0) fmt_error("non-canonical Bech32 key data");
    return ret;
}

std::pair<std::string, Bytes> bech32_decode(std::string_view value) {
    if (value.empty()) fmt_error("empty Bech32 key");
    // ASCII case folding; upstream uses Unicode to_lowercase/to_uppercase.
    const auto lower = ascii_lower(value);
    const bool is_lower = lower == value;
    const bool is_upper = ascii_upper(value) == value;
    if (!is_lower && !is_upper) fmt_error("mixed-case Bech32 key");
    const auto pos = lower.rfind('1');
    if (pos == std::string::npos || pos < 1 || pos + 7 > lower.size()) fmt_error("invalid Bech32 key separator");
    std::string hrp = lower.substr(0, pos);
    std::vector<std::uint32_t> values;
    for (std::size_t i = pos + 1; i < lower.size(); ++i) {
        auto idx = BECH32_CHARSET.find(lower[i]);
        if (idx == std::string_view::npos || static_cast<unsigned char>(lower[i]) >= 0x80) {
            fmt_error("invalid Bech32 key character");
        }
        values.push_back(static_cast<std::uint32_t>(idx));
    }
    auto input = hrp_expand(hrp);
    input.insert(input.end(), values.begin(), values.end());
    if (bech32_polymod(input) != 1) fmt_error("invalid Bech32 key checksum");
    return {hrp, convert_bits(values.data(), values.size() - 6, 5, 8)};
}

std::optional<Bytes> b64_url_decode(std::string_view value) {
    std::string s;
    for (char c : value) {
        const bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (alnum || c == '-' || c == '_' || c == '=') s.push_back(c == '-' ? '+' : c == '_' ? '/' : c);
    }
    if (s.size() % 4 == 1) return std::nullopt;
    if (s.size() % 4 != 0) s.append(4 - s.size() % 4, '=');
    return base64_decode(s);
}

}  // namespace

bool is_age_armored(std::string_view data) {
    std::size_t start = 0;
    while (start < data.size() && is_ascii_ws(data[start])) ++start;
    return starts_with(data.substr(start), AGE_ARMOR_BEGIN);
}

bool is_age_binary(std::string_view data) { return starts_with(data, AGE_BINARY_HEADER); }

Bytes decrypt_age_if_needed(std::string_view data, std::string_view secret_key) {
    if (is_age_armored(data)) {
        if (secret_key.empty()) dec_error("age armored subscription requires a secretKey");
        return decrypt_age_x25519(data, secret_key, true);
    }
    if (is_age_binary(data)) fmt_error("only age X25519 ASCII armor is supported");
    return Bytes(data);
}

Bytes decrypt_age_x25519(std::string_view data, std::string_view secret_key, bool armor_only) {
    if (secret_key.empty()) dec_error("missing age X25519 secret key");
    Bytes raw;
    if (is_age_armored(data)) {
        raw = decode_ascii_armor(data);
    } else {
        if (armor_only) fmt_error("expected age ASCII armor");
        raw = Bytes(data);
    }
    auto identity = decode_age_x25519_secret_key(secret_key);
    auto parsed = parse_age_file(raw);
    auto file_key = unwrap_file_key(parsed, identity);
    return decrypt_payload(parsed.payload, file_key);
}

Bytes decode_age_x25519_secret_key(std::string_view secret_key) {
    auto [hrp, data] = bech32_decode(trim(secret_key));
    if (hrp != AGE_X25519_SECRET_HRP) fmt_error("unsupported age secret key type");
    if (data.size() != 32) fmt_error("invalid age X25519 secret key length");
    return data;
}

Bytes fernet_decrypt(std::string_view token, std::string_view key) {
    auto key_bytes = b64_url_decode(key);
    if (!key_bytes) throw FernetError("invalid fernet key");
    if (key_bytes->size() != 32) throw FernetError("fernet key must be 32 url-safe base64-encoded bytes");
    auto data = b64_url_decode(token);
    if (!data) throw FernetError("invalid fernet token");
    if (data->size() < 1 + 8 + 16 + 32 || static_cast<unsigned char>((*data)[0]) != 0x80) {
        throw FernetError("invalid fernet token");
    }
    const std::string_view all(*data);
    const auto payload = all.substr(0, all.size() - 32);
    const auto mac_part = all.substr(all.size() - 32);
    auto mac = hmac_sha256(std::string_view(*key_bytes).substr(0, 16), payload);
    if (CRYPTO_memcmp(mac.data(), mac_part.data(), 32) != 0) throw FernetError("fernet HMAC mismatch");

    const auto aes_key = std::string_view(*key_bytes).substr(16, 16);
    const auto iv = payload.substr(9, 16);
    const auto ciphertext = payload.substr(25);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    Bytes plain(ciphertext.size() + 16, '\0');
    int len = 0;
    int final_len = 0;
    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, u8(aes_key), u8(iv)) != 1 ||
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()), &len, u8(ciphertext),
                          static_cast<int>(ciphertext.size())) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()) + len, &final_len) != 1) {
        throw FernetError("fernet padding error");
    }
    plain.resize(static_cast<std::size_t>(len + final_len));
    return plain;
}

Bytes xor_text(std::string_view text, std::string_view key) {
    if (key.empty()) return {};
    Bytes out(text.size(), '\0');
    for (std::size_t i = 0; i < text.size(); ++i) out[i] = static_cast<char>(text[i] ^ key[i % key.size()]);
    return out;
}

std::string gen_xor_key() {
    constexpr std::string_view K =
        "gAAAAABm_4FjusqGHkkjViQHFa10GJ2zMI36zQPyc_pgJPAeeZDfn95m0sVq1-GwghAS4G9MYg2oVO8UAOB96j7lMW7pguZYn8SOFcx4lGmPzmmQzCsjV9g=";
    constexpr std::string_view BASE_KEY = "mRNnwgqSP6l7DZKzOGjJyOsWX6___NhNGgu6YWgWPKM=";
    try {
        return utf8_lossy(fernet_decrypt(K, BASE_KEY));
    } catch (const FernetError&) {
        return {};
    }
}

std::string sha256_32bytes(std::string_view data) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_Digest(data.data(), data.size(), digest, &len, EVP_sha256(), nullptr);
    return hex_encode(std::string_view(reinterpret_cast<const char*>(digest), len)).substr(0, 32);
}

}  // namespace koipy::safe
