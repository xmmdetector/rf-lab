add_library(rflab_cal STATIC
    src/touchstone.cpp
    src/scalar_cal.cpp
    src/vna_cal.cpp
    src/rf_metrics.cpp
    src/pro_rf_math.cpp
)
add_library(rflab::cal ALIAS rflab_cal)

target_include_directories(rflab_cal PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_features(rflab_cal PUBLIC cxx_std_20)

target_link_libraries(rflab_cal PUBLIC
    rflab::core
    nlohmann_json::nlohmann_json
)

if(MSVC)
    target_compile_options(rflab_cal PRIVATE /W4)
else()
    target_compile_options(rflab_cal PRIVATE -Wall -Wextra -Wpedantic)
endif()
