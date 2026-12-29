add_library(rflab_ffi SHARED
    src/rflab_capi.cpp
)

add_library(rflab::ffi ALIAS rflab_ffi)

set_target_properties(rflab_ffi PROPERTIES
    RUNTIME_OUTPUT_NAME "rflab_core"
    LIBRARY_OUTPUT_NAME "rflab_core"
    ARCHIVE_OUTPUT_NAME "rflab_ffi"
    WINDOWS_EXPORT_ALL_SYMBOLS OFF
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
)

target_compile_definitions(rflab_ffi
    PRIVATE
        RFLAB_FFI_EXPORTS
    INTERFACE
        RFLAB_FFI_SHARED
)

target_compile_features(rflab_ffi PRIVATE cxx_std_20)

target_include_directories(rflab_ffi
    PUBLIC
        "${CMAKE_SOURCE_DIR}/sdk"
)

target_link_libraries(rflab_ffi
    PRIVATE
        rflab::core
        rflab::transport
        rflab::cal
        rflab::drivers
        rflab::engine
        rflab::sim
        nlohmann_json::nlohmann_json
)

if(MSVC)
    target_compile_options(rflab_ffi PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_ffi PRIVATE -Wall -Wextra -Wpedantic)
endif()
