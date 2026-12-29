add_executable(rflab_tests
    unit/test_cal_and_metrics.cpp
    unit/test_drivers_and_quirks.cpp
    unit/test_chronograph_and_scan.cpp
    unit/test_pro_rf_math.cpp
    integration/test_e2e_virtual_bench.cpp
    integration/test_pro_rf_e2e.cpp
    integration/test_safety_and_faults.cpp
    integration/test_capi_and_plugin.cpp
    integration/test_server_security_and_mcp.cpp
)

target_compile_features(rflab_tests PRIVATE cxx_std_20)

target_compile_definitions(rflab_tests
    PRIVATE
        RFLAB_FFI_SHARED
        RFLAB_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
        RFLAB_BIN_DIR="${CMAKE_BINARY_DIR}/bin"
)

target_link_libraries(rflab_tests
    PRIVATE
        Catch2::Catch2WithMain
        rflab::core
        rflab::transport
        rflab::cal
        rflab::drivers
        rflab::engine
        rflab::sim
        rflab_ffi
        nlohmann_json::nlohmann_json
)

if(WIN32)
    target_link_libraries(rflab_tests PRIVATE ws2_32)
endif()

if(TARGET sample_custom_driver)
    add_dependencies(rflab_tests sample_custom_driver)
endif()

if(TARGET rflab_server)
    add_dependencies(rflab_tests rflab_server)
endif()

if(MSVC)
    target_compile_options(rflab_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Unified and tag-partitioned CTest verification gates
add_test(NAME rflab_all_tests
    COMMAND rflab_tests
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_unit_tests
    COMMAND rflab_tests "[unit]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_quirks_tests
    COMMAND rflab_tests "[quirks]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_integration_tests
    COMMAND rflab_tests "[integration]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_safety_tests
    COMMAND rflab_tests "[safety]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_capi_tests
    COMMAND rflab_tests "[capi]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_pro_rf_tests
    COMMAND rflab_tests "[pro_rf]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_security_tests
    COMMAND rflab_tests "[security]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)

add_test(NAME rflab_mcp_tests
    COMMAND rflab_tests "[mcp]"
    WORKING_DIRECTORY $<TARGET_FILE_DIR:rflab_tests>
)
