cmake_minimum_required(VERSION 3.20)
project(koipy_cpp VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KOIPY_PCRE2_JIT "Opt in to PCRE2 native-code matching instead of the interpreter" OFF)
option(KOIPY_BUILD_TESTS "Build unit tests" ON)
option(KOIPY_WITH_CURL "Build the HTTP subscription fetcher (libcurl)" ON)
# Open libcurl and FreeType on first use rather than linking them, so that
# starting the program does not load them and their ~30 dependencies (see
# src/core/curl_dlopen.cpp and src/core/freetype_dlopen.cpp).
include(CMakeDependentOption)
cmake_dependent_option(KOIPY_LAZY_LIBS "Load libcurl and FreeType at first use instead of linking them" ON
                       "UNIX;NOT APPLE" OFF)

find_package(PkgConfig REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)
find_package(OpenSSL 3.0 REQUIRED)
find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(PCRE2 REQUIRED IMPORTED_TARGET libpcre2-8)
pkg_check_modules(LIBYAML REQUIRED IMPORTED_TARGET yaml-0.1)
find_package(Freetype REQUIRED)
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)
if(KOIPY_WITH_CURL)
  find_package(CURL REQUIRED)
endif()

file(GLOB_RECURSE KOIPY_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
if(NOT KOIPY_WITH_CURL)
  list(FILTER KOIPY_SOURCES EXCLUDE REGEX ".*/collector/http_fetch\\.cpp$")
endif()

# Built-in zh-CN language pack, embedded like upstream's include_str!.
set(KOIPY_EMBED_ZH ${CMAKE_CURRENT_BINARY_DIR}/embedded_zh_cn.cpp)
add_custom_command(
  OUTPUT ${KOIPY_EMBED_ZH}
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/resources/localization/zh-CN.yml
          -DOUT=${KOIPY_EMBED_ZH} -DNAME=zh_cn_yml -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/localization/zh-CN.yml ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  VERBATIM)
list(APPEND KOIPY_SOURCES ${KOIPY_EMBED_ZH})

# utils/src/export_emoji_list.txt, embedded like upstream's include_str!.
set(KOIPY_EMBED_EMOJI ${CMAKE_CURRENT_BINARY_DIR}/embedded_emoji_list.cpp)
add_custom_command(
  OUTPUT ${KOIPY_EMBED_EMOJI}
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/data/export_emoji_list.txt
          -DOUT=${KOIPY_EMBED_EMOJI} -DNAME=export_emoji_list -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/export_emoji_list.txt ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  VERBATIM)
list(APPEND KOIPY_SOURCES ${KOIPY_EMBED_EMOJI})

# bot/build.rs: an injected value wins unless it is empty or "unknown".
set(KOIPY_COMMIT_VALUE "$ENV{KOIPY_COMMIT}")
string(STRIP "${KOIPY_COMMIT_VALUE}" KOIPY_COMMIT_VALUE)
if(KOIPY_COMMIT_VALUE STREQUAL "" OR KOIPY_COMMIT_VALUE STREQUAL "unknown")
  execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                  OUTPUT_VARIABLE KOIPY_COMMIT_VALUE OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE _git_result ERROR_QUIET)
  if(NOT _git_result EQUAL 0 OR KOIPY_COMMIT_VALUE STREQUAL "")
    set(KOIPY_COMMIT_VALUE "unknown")
  endif()
endif()
set(KOIPY_BUILD_TIME_VALUE "$ENV{KOIPY_BUILD_TIME}")
string(STRIP "${KOIPY_BUILD_TIME_VALUE}" KOIPY_BUILD_TIME_VALUE)
if(KOIPY_BUILD_TIME_VALUE STREQUAL "" OR KOIPY_BUILD_TIME_VALUE STREQUAL "unknown")
  # string(TIMESTAMP) honours SOURCE_DATE_EPOCH.
  string(TIMESTAMP KOIPY_BUILD_TIME_VALUE "%Y-%m-%dT%H:%M:%SZ" UTC)
endif()
set_source_files_properties(src/core/version.cpp PROPERTIES COMPILE_DEFINITIONS
  "KOIPY_COMMIT=\"${KOIPY_COMMIT_VALUE}\";KOIPY_BUILD_TIME=\"${KOIPY_BUILD_TIME_VALUE}\"")

add_library(koipy_core STATIC ${KOIPY_SOURCES})
add_library(koipy::core ALIAS koipy_core)
if(KOIPY_PCRE2_JIT)
  set_property(SOURCE src/core/regex.cpp APPEND PROPERTY COMPILE_DEFINITIONS KOIPY_PCRE2_JIT=1)
endif()
target_include_directories(koipy_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(koipy_core
  PUBLIC nlohmann_json::nlohmann_json
  PRIVATE PkgConfig::LIBYAML OpenSSL::SSL OpenSSL::Crypto PkgConfig::PCRE2 Boost::headers Threads::Threads
          PNG::PNG ZLIB::ZLIB ${CMAKE_DL_LIBS})
if(KOIPY_LAZY_LIBS)
  target_include_directories(koipy_core PRIVATE ${FREETYPE_INCLUDE_DIRS})
  target_compile_definitions(koipy_core PRIVATE KOIPY_FREETYPE_DLOPEN=1)
else()
  target_link_libraries(koipy_core PRIVATE Freetype::Freetype)
endif()
if(KOIPY_WITH_CURL)
  if(KOIPY_LAZY_LIBS)
    target_include_directories(koipy_core PRIVATE ${CURL_INCLUDE_DIRS})
    target_compile_definitions(koipy_core PRIVATE KOIPY_CURL_DLOPEN=1)
  else()
    target_link_libraries(koipy_core PRIVATE CURL::libcurl)
  endif()
  target_compile_definitions(koipy_core PUBLIC KOIPY_WITH_CURL=1)
endif()
if(MSVC)
  target_compile_options(koipy_core PRIVATE /W4)
else()
  target_compile_options(koipy_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(koipy app/main.cpp app/bot_main.cpp)
target_link_libraries(koipy PRIVATE koipy::core)

if(KOIPY_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS koipy RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
