find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(koipy_tests
    config_test.cpp
    localization_test.cpp
    types_test.cpp
    miaospeed_types_test.cpp
    transport_test.cpp
    golden_test.cpp
    json_reader_test.cpp
    golden_bot_cases.cpp
    golden_bot_cmd_cases.cpp
    golden_rest_cases.cpp
    golden_pipeline_cases.cpp
    golden_view_cases.cpp
    golden_export_cases.cpp
    golden_draw_cases.cpp
    draw_test.cpp
    bot_command_test.cpp
    telegram_runner_test.cpp
    tdlib_test.cpp
    unit_test.cpp
    pipeline_test.cpp
    connections_test.cpp
    views_test.cpp
    client_progress_test.cpp
    cron_test.cpp
    service_test.cpp
    submit_test.cpp
    netmetrics_test.cpp
    health_test.cpp
    cache_test.cpp
    executor_test.cpp
    sub_collector_test.cpp
    publishing_test.cpp
    job_test.cpp
    task_command_test.cpp
    export_test.cpp
    logo_test.cpp
    reverse_pool_test.cpp
    sub_command_test.cpp
    background_test.cpp
    callbacks_test.cpp
    invite_test.cpp
    guest_test.cpp
    perf_test.cpp
    download_test.cpp
    webapi_test.cpp
    webapi_server_test.cpp
    born_scheme_test.cpp
)
target_link_libraries(koipy_tests PRIVATE koipy::core GTest::gtest GTest::gtest_main ZLIB::ZLIB)
target_compile_definitions(koipy_tests PRIVATE KOIPY_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    KOIPY_RESOURCES_DIR="${PROJECT_SOURCE_DIR}/resources")
gtest_discover_tests(koipy_tests)

add_test(NAME koipy_cli_version COMMAND koipy --version)
add_test(NAME koipy_cli_parse COMMAND koipy parse "trojan://pw@t.example.com:443#t")
add_test(NAME koipy_cli_run_check_config
    COMMAND koipy run -c ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/run-config.yaml
            --data-dir ${CMAKE_CURRENT_BINARY_DIR}/run-data --check-config)
set_tests_properties(koipy_cli_run_check_config PROPERTIES PASS_REGULAR_EXPRESSION "123456:\\*\\*\\*gghh")
add_test(NAME koipy_cli_run_missing_tdjson
    COMMAND koipy run -c ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/run-config.yaml
            --data-dir ${CMAKE_CURRENT_BINARY_DIR}/run-data --tdjson /nonexistent/libtdjson.so)
set_tests_properties(koipy_cli_run_missing_tdjson PROPERTIES WILL_FAIL TRUE)
