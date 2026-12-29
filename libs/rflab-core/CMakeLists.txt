add_library(rflab_core STATIC
    src/core_utils.cpp
    include/rflab/core/result.hpp
    include/rflab/core/types.hpp
    include/rflab/core/units.hpp
    include/rflab/core/event_bus.hpp
    include/rflab/core/measurement_types.hpp
    include/rflab/core/json_serialization.hpp
)

add_library(rflab::core ALIAS rflab_core)

target_include_directories(rflab_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(rflab_core
    PUBLIC
        nlohmann_json::nlohmann_json
)

target_compile_features(rflab_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(rflab_core PRIVATE /W4)
else()
    target_compile_options(rflab_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
