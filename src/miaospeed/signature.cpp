#include "koipy/miaospeed/signature.hpp"

#include <openssl/evp.h>

#include <memory>
#include <stdexcept>
#include <vector>

#include "koipy/strutil.hpp"

namespace koipy::miaospeed {

namespace {

using CtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

CtxPtr new_ctx() {
    CtxPtr ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) throw std::runtime_error("EVP_MD_CTX_new failed");
    return ctx;
}

std::string digest_of(const EVP_MD_CTX* ctx) {
    auto copy = new_ctx();
    EVP_MD_CTX_copy_ex(copy.get(), ctx);
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_DigestFinal_ex(copy.get(), out, &len);
    return std::string(reinterpret_cast<const char*>(out), len);
}

}  // namespace

std::string hash_ms(std::string_view build_token, std::string_view token, std::string_view request) {
    std::vector<std::string> tokens{std::string(token)};
    for (auto& part : split(trim(build_token), "|")) tokens.push_back(std::move(part));

    auto hasher = new_ctx();
    EVP_DigestInit_ex(hasher.get(), EVP_sha512(), nullptr);
    EVP_DigestUpdate(hasher.get(), request.data(), request.size());
    for (const auto& raw : tokens) {
        const std::string t = raw.empty() ? "SOME_TOKEN" : raw;
        // Python's hashlib digest() does not finalise the running state.
        auto current = digest_of(hasher.get());
        EVP_DigestUpdate(hasher.get(), t.data(), t.size());
        EVP_DigestUpdate(hasher.get(), current.data(), current.size());
    }
    auto final_digest = digest_of(hasher.get());
    auto b64 = base64_encode(final_digest);
    for (auto& ch : b64) {
        if (ch == '+') ch = '-';
        if (ch == '/') ch = '_';
    }
    return b64;
}

}  // namespace koipy::miaospeed
