// libcurl, loaded on first use instead of at start-up.
//
// Linking libcurl makes every start load it and the ~28 libraries it depends
// on (TLS, LDAP, Kerberos, SSH, IDN, ...), which was most of the time a bare
// `koipy --version` spent in the dynamic loader. With KOIPY_CURL_DLOPEN the
// curl entry points the project uses are defined here and forward to the
// real ones in libcurl.so.4, opened the first time any of them is called.
// The binary only needs the library when it actually fetches something.
#if defined(KOIPY_CURL_DLOPEN)

#define CURL_DISABLE_TYPECHECK
#include <curl/curl.h>
#include <dlfcn.h>

#include <cstdarg>
#include <initializer_list>

namespace {

struct CurlApi {
    CURLcode (*global_init)(long) = nullptr;
    CURL* (*easy_init)() = nullptr;
    CURLcode (*easy_setopt)(CURL*, CURLoption, ...) = nullptr;
    CURLcode (*easy_perform)(CURL*) = nullptr;
    void (*easy_cleanup)(CURL*) = nullptr;
    CURLcode (*easy_getinfo)(CURL*, CURLINFO, ...) = nullptr;
    const char* (*easy_strerror)(CURLcode) = nullptr;
    curl_slist* (*slist_append)(curl_slist*, const char*) = nullptr;
    void (*slist_free_all)(curl_slist*) = nullptr;
    bool ok = false;
};

template <class F>
bool bind(void* lib, const char* name, F& fn) {
    fn = reinterpret_cast<F>(dlsym(lib, name));
    return fn != nullptr;
}

CurlApi load() {
    CurlApi api;
    void* lib = nullptr;
    for (const char* name : {"libcurl.so.4", "libcurl.so", "libcurl-gnutls.so.4"}) {
        lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (lib) break;
    }
    if (!lib) return api;
    api.ok = bind(lib, "curl_global_init", api.global_init) && bind(lib, "curl_easy_init", api.easy_init) &&
             bind(lib, "curl_easy_setopt", api.easy_setopt) && bind(lib, "curl_easy_perform", api.easy_perform) &&
             bind(lib, "curl_easy_cleanup", api.easy_cleanup) && bind(lib, "curl_easy_getinfo", api.easy_getinfo) &&
             bind(lib, "curl_easy_strerror", api.easy_strerror) && bind(lib, "curl_slist_append", api.slist_append) &&
             bind(lib, "curl_slist_free_all", api.slist_free_all);
    return api;  // the library stays open for the life of the process
}

const CurlApi* curl_api() {
    static const CurlApi api = load();
    return api.ok ? &api : nullptr;
}

using AnyFunction = void (*)();

}  // namespace

// The signatures below are curl.h's, whose last named parameter is an enum;
// clang warns that va_start after an enum may see a promoted value. CURLoption
// and CURLINFO are int-sized, and libcurl itself reads them the same way.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wvarargs"
#endif

extern "C" {

CURLcode curl_global_init(long flags) {
    const CurlApi* api = curl_api();
    return api ? api->global_init(flags) : CURLE_FAILED_INIT;
}

CURL* curl_easy_init(void) {
    const CurlApi* api = curl_api();
    return api ? api->easy_init() : nullptr;
}

// Every option takes exactly one argument, whose type its number's range
// gives (curl.h's CURLOPTTYPE_* bases), as curl itself reads it.
CURLcode curl_easy_setopt(CURL* curl, CURLoption option, ...) {
    const CurlApi* api = curl_api();
    if (!api) return CURLE_FAILED_INIT;
    va_list args;
    va_start(args, option);
    CURLcode rc;
    if (option < CURLOPTTYPE_OBJECTPOINT) {
        long value = va_arg(args, long);
        rc = api->easy_setopt(curl, option, value);
    } else if (option < CURLOPTTYPE_FUNCTIONPOINT) {
        void* value = va_arg(args, void*);
        rc = api->easy_setopt(curl, option, value);
    } else if (option < CURLOPTTYPE_OFF_T) {
        AnyFunction value = va_arg(args, AnyFunction);
        rc = api->easy_setopt(curl, option, value);
    } else if (option < CURLOPTTYPE_BLOB) {
        curl_off_t value = va_arg(args, curl_off_t);
        rc = api->easy_setopt(curl, option, value);
    } else {
        void* value = va_arg(args, void*);
        rc = api->easy_setopt(curl, option, value);
    }
    va_end(args);
    return rc;
}

CURLcode curl_easy_perform(CURL* curl) {
    const CurlApi* api = curl_api();
    return api ? api->easy_perform(curl) : CURLE_FAILED_INIT;
}

void curl_easy_cleanup(CURL* curl) {
    if (const CurlApi* api = curl_api()) api->easy_cleanup(curl);
}

// Every CURLINFO_* takes one pointer to where the value goes.
CURLcode curl_easy_getinfo(CURL* curl, CURLINFO info, ...) {
    const CurlApi* api = curl_api();
    if (!api) return CURLE_FAILED_INIT;
    va_list args;
    va_start(args, info);
    void* out = va_arg(args, void*);
    va_end(args);
    return api->easy_getinfo(curl, info, out);
}

const char* curl_easy_strerror(CURLcode code) {
    const CurlApi* api = curl_api();
    return api ? api->easy_strerror(code) : "libcurl (libcurl.so.4) could not be loaded";
}

curl_slist* curl_slist_append(curl_slist* list, const char* text) {
    const CurlApi* api = curl_api();
    return api ? api->slist_append(list, text) : nullptr;
}

void curl_slist_free_all(curl_slist* list) {
    if (const CurlApi* api = curl_api()) api->slist_free_all(list);
}

}  // extern "C"

#endif  // KOIPY_CURL_DLOPEN
