add_library(rflab_engine STATIC
    src/chronograph.cpp
    src/capability_scanner.cpp
    src/safety_interlock.cpp
    src/sweep_executor.cpp
    src/data_recorder.cpp
    src/lab_session.cpp
    include/rflab/engine/chronograph.hpp
    include/rflab/engine/capability_scanner.hpp
    include/rflab/engine/safety_interlock.hpp
    include/rflab/engine/sweep_plan.hpp
    include/rflab/engine/data_recorder.hpp
    include/rflab/engine/lab_session.hpp
)

add_library(rflab::engine ALIAS rflab_engine)

target_include_directories(rflab_engine
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_features(rflab_engine PUBLIC cxx_std_20)

target_link_libraries(rflab_engine
    PUBLIC
        rflab::core
        rflab::transport
        rflab::cal
        rflab::drivers
        nlohmann_json::nlohmann_json
)

if(MSVC)
    target_compile_options(rflab_engine PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()
