#include "koipy/miaospeed/signature.hpp"

// The running SHA-512 state is copied for every intermediate digest. OpenSSL's
// low-level SHA512_CTX is a plain struct, so a copy is a memcpy; EVP contexts
// allocate on every copy. The low-level API is deprecated in OpenSSL 3 but
// still built by default; builds without it fall back to EVP.
#ifndef OPENSSL_SUPPRESS_DEPRECATED
#define OPENSSL_SUPPRESS_DEPRECATED
#endif
#include <openssl/evp.h>
#include <openssl/opensslconf.h>
#include <openssl/sha.h>

#include <memory>
#include <stdexcept>

#include "koipy/strutil.hpp"

namespace koipy::miaospeed {

namespace {

#if defined(OPENSSL_NO_DEPRECATED_3_0)

using CtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
using MdPtr = std::unique_ptr<EVP_MD, decltype(&EVP_MD_free)>;

const EVP_MD* sha512() {
    static const MdPtr md(EVP_MD_fetch(nullptr, "SHA512", nullptr), &EVP_MD_free);
    if (!md) throw std::runtime_error("EVP_MD_fetch(SHA512) failed");
    return md.get();
}

EVP_MD_CTX* reusable_ctx(CtxPtr& slot) {
    if (!slot) slot.reset(EVP_MD_CTX_new());
    if (!slot) throw std::runtime_error("EVP_MD_CTX_new failed");
    return slot.get();
}

class Sha512 {
public:
    Sha512() {
        thread_local CtxPtr hasher_slot(nullptr, &EVP_MD_CTX_free);
        thread_local CtxPtr scratch_slot(nullptr, &EVP_MD_CTX_free);
        hasher_ = reusable_ctx(hasher_slot);
        scratch_ = reusable_ctx(scratch_slot);
        if (EVP_DigestInit_ex(hasher_, sha512(), nullptr) != 1) throw std::runtime_error("EVP_DigestInit_ex failed");
    }
    void update(const void* data, std::size_t len) { EVP_DigestUpdate(hasher_, data, len); }
    // Digest of the running state without finalising it.
    void peek(unsigned char out[64]) {
        unsigned int len = 0;
        if (EVP_MD_CTX_copy_ex(scratch_, hasher_) != 1 || EVP_DigestFinal_ex(scratch_, out, &len) != 1)
            throw std::runtime_error("SHA-512 digest failed");
    }

private:
    EVP_MD_CTX* hasher_;
    EVP_MD_CTX* scratch_;
};

#else

class Sha512 {
public:
    Sha512() { SHA512_Init(&ctx_); }
    void update(const void* data, std::size_t len) { SHA512_Update(&ctx_, data, len); }
    // Digest of the running state without finalising it (Python's hashlib
    // digest()): finalise a copy.
    void peek(unsigned char out[64]) {
        SHA512_CTX copy = ctx_;
        SHA512_Final(out, &copy);
    }

private:
    SHA512_CTX ctx_;
};

#endif

}  // namespace

std::string hash_ms(std::string_view build_token, std::string_view token, std::string_view request) {
    Sha512 hasher;
    hasher.update(request.data(), request.size());
    unsigned char current[64];
    auto absorb = [&](std::string_view raw) {
        std::string_view t = raw.empty() ? std::string_view("SOME_TOKEN") : raw;
        hasher.peek(current);
        hasher.update(t.data(), t.size());
        hasher.update(current, sizeof current);
    };
    absorb(token);
    // build_token.trim().split('|'), without materialising the parts.
    std::string_view rest = trim(build_token);
    while (true) {
        std::size_t bar = rest.find('|');
        absorb(rest.substr(0, bar));
        if (bar == std::string_view::npos) break;
        rest.remove_prefix(bar + 1);
    }
    hasher.peek(current);

    auto b64 = base64_encode(std::string_view(reinterpret_cast<const char*>(current), sizeof current));
    for (auto& ch : b64) {
        if (ch == '+') ch = '-';
        if (ch == '/') ch = '_';
    }
    return b64;
}

}  // namespace koipy::miaospeed
