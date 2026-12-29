add_executable(rflab_cli
    src/main.cpp
)

set_target_properties(rflab_cli PROPERTIES
    OUTPUT_NAME "rflab-cli"
)

target_compile_features(rflab_cli PRIVATE cxx_std_20)

target_link_libraries(rflab_cli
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
    target_compile_options(rflab_cli PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()
