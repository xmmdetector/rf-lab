add_library(rflab_drivers STATIC
    src/scpi_output_parser.cpp
    src/scpi_profile_driver.cpp
    src/pxi_adapter_driver.cpp
    src/plugin_driver.cpp
    src/driver_registry.cpp
)

add_library(rflab::drivers ALIAS rflab_drivers)

target_include_directories(rflab_drivers
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/sdk
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(rflab_drivers PUBLIC cxx_std_20)

target_link_libraries(rflab_drivers
    PUBLIC
        rflab::core
        rflab::transport
        nlohmann_json::nlohmann_json
)

if(WIN32)
    target_compile_definitions(rflab_drivers
        PRIVATE
            WIN32_LEAN_AND_MEAN
            NOMINMAX
    )
endif()

if(MSVC)
    target_compile_options(rflab_drivers PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_drivers PRIVATE -Wall -Wextra -Wpedantic)
endif()
