#include "koipy/miaospeed/signature.hpp"

#include <openssl/evp.h>

#include <memory>
#include <stdexcept>

#include "koipy/strutil.hpp"

namespace koipy::miaospeed {

namespace {

using CtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
using MdPtr = std::unique_ptr<EVP_MD, decltype(&EVP_MD_free)>;

// Fetched once: EVP_sha512() makes every EVP_DigestInit_ex look the
// implementation up again.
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

// Digest of the running state without finalising it (Python's hashlib
// digest()): finalise a copy in `scratch`.
void digest_of(const EVP_MD_CTX* ctx, EVP_MD_CTX* scratch, unsigned char* out, unsigned int* len) {
    if (EVP_MD_CTX_copy_ex(scratch, ctx) != 1 || EVP_DigestFinal_ex(scratch, out, len) != 1)
        throw std::runtime_error("SHA-512 digest failed");
}

}  // namespace

std::string hash_ms(std::string_view build_token, std::string_view token, std::string_view request) {
    // Both contexts are reused across calls on a thread, so a signature costs
    // no allocations beyond OpenSSL's own context copies.
    thread_local CtxPtr hasher_slot(nullptr, &EVP_MD_CTX_free);
    thread_local CtxPtr scratch_slot(nullptr, &EVP_MD_CTX_free);
    EVP_MD_CTX* hasher = reusable_ctx(hasher_slot);
    EVP_MD_CTX* scratch = reusable_ctx(scratch_slot);

    if (EVP_DigestInit_ex(hasher, sha512(), nullptr) != 1) throw std::runtime_error("EVP_DigestInit_ex failed");
    EVP_DigestUpdate(hasher, request.data(), request.size());
    unsigned char current[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    auto absorb = [&](std::string_view raw) {
        std::string_view t = raw.empty() ? std::string_view("SOME_TOKEN") : raw;
        digest_of(hasher, scratch, current, &len);
        EVP_DigestUpdate(hasher, t.data(), t.size());
        EVP_DigestUpdate(hasher, current, len);
    };
    absorb(token);
    for (const auto& part : split(trim(build_token), "|")) absorb(part);
    digest_of(hasher, scratch, current, &len);

    auto b64 = base64_encode(std::string_view(reinterpret_cast<const char*>(current), len));
    for (auto& ch : b64) {
        if (ch == '+') ch = '-';
        if (ch == '/') ch = '_';
    }
    return b64;
}

}  // namespace koipy::miaospeed
