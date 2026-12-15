cmake_minimum_required(VERSION 3.20)
project(koipy_cpp VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KOIPY_BUILD_TESTS "Build unit tests" ON)
option(KOIPY_WITH_CURL "Build the HTTP subscription fetcher (libcurl)" ON)

find_package(PkgConfig REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)
find_package(OpenSSL 3.0 REQUIRED)
find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
pkg_check_modules(LIBYAML REQUIRED IMPORTED_TARGET yaml-0.1)
if(KOIPY_WITH_CURL)
  find_package(CURL REQUIRED)
endif()

file(GLOB_RECURSE KOIPY_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
if(NOT KOIPY_WITH_CURL)
  list(FILTER KOIPY_SOURCES EXCLUDE REGEX ".*/collector/http_fetch\\.cpp$")
endif()

add_library(koipy_core STATIC ${KOIPY_SOURCES})
add_library(koipy::core ALIAS koipy_core)
target_include_directories(koipy_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(koipy_core
  PUBLIC nlohmann_json::nlohmann_json
  PRIVATE PkgConfig::LIBYAML OpenSSL::SSL OpenSSL::Crypto PkgConfig::PCRE2 Boost::headers Threads::Threads)
if(KOIPY_WITH_CURL)
  target_link_libraries(koipy_core PRIVATE CURL::libcurl)
  target_compile_definitions(koipy_core PUBLIC KOIPY_WITH_CURL=1)
endif()
if(MSVC)
  target_compile_options(koipy_core PRIVATE /W4)
else()
  target_compile_options(koipy_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(koipy app/main.cpp)
target_link_libraries(koipy PRIVATE koipy::core)

if(KOIPY_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS koipy RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
