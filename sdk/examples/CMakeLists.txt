add_library(sample_custom_driver SHARED
    sample_custom_driver.c
)

set_target_properties(sample_custom_driver PROPERTIES
    OUTPUT_NAME "sample_custom_driver"
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    WINDOWS_EXPORT_ALL_SYMBOLS OFF
)

target_include_directories(sample_custom_driver
    PUBLIC
        "${CMAKE_SOURCE_DIR}/sdk"
)

if(MSVC)
    target_compile_options(sample_custom_driver PRIVATE /W4 /permissive-)
else()
    target_compile_options(sample_custom_driver PRIVATE -Wall -Wextra -Wpedantic)
endif()
