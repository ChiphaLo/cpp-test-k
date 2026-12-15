find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(koipy_tests
    config_test.cpp
    localization_test.cpp
    types_test.cpp
    miaospeed_types_test.cpp
    transport_test.cpp
    golden_test.cpp
    golden_bot_cases.cpp
    golden_bot_cmd_cases.cpp
    bot_command_test.cpp
    telegram_runner_test.cpp
    tdlib_test.cpp
    unit_test.cpp
)
target_link_libraries(koipy_tests PRIVATE koipy::core GTest::gtest GTest::gtest_main)
target_compile_definitions(koipy_tests PRIVATE KOIPY_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    KOIPY_RESOURCES_DIR="${PROJECT_SOURCE_DIR}/resources")
gtest_discover_tests(koipy_tests)

add_test(NAME koipy_cli_version COMMAND koipy --version)
add_test(NAME koipy_cli_parse COMMAND koipy parse "trojan://pw@t.example.com:443#t")
