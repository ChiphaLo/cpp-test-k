#include "koipy/version.hpp"

#ifndef KOIPY_COMMIT
#define KOIPY_COMMIT "unknown"
#endif
#ifndef KOIPY_BUILD_TIME
#define KOIPY_BUILD_TIME "unknown"
#endif

namespace koipy {

const char* build_commit() { return KOIPY_COMMIT; }
const char* build_time() { return KOIPY_BUILD_TIME; }

}  // namespace koipy
