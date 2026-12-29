add_executable(rflab_server
    src/main.cpp
    src/security.cpp
    src/studio_controller.cpp
    src/mcp_handler.cpp
    src/http_server.cpp
)

set_target_properties(rflab_server PROPERTIES
    OUTPUT_NAME "rflab-server"
)

target_include_directories(rflab_server
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_features(rflab_server PRIVATE cxx_std_20)

target_link_libraries(rflab_server
    PRIVATE
        rflab::core
        rflab::transport
        rflab::cal
        rflab::drivers
        rflab::engine
        rflab::sim
        nlohmann_json::nlohmann_json
)

if(WIN32)
    target_link_libraries(rflab_server PRIVATE ws2_32 bcrypt)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(rflab_server PRIVATE Threads::Threads)
endif()

if(MSVC)
    target_compile_options(rflab_server PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_server PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(rflab_studio
    src/studio_launcher.cpp
)

set_target_properties(rflab_studio PROPERTIES
    OUTPUT_NAME "rflab-studio"
)

target_compile_features(rflab_studio PRIVATE cxx_std_20)

if(WIN32)
    target_link_libraries(rflab_studio PRIVATE ws2_32 bcrypt shell32)
endif()

if(MSVC)
    target_compile_options(rflab_studio PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_studio PRIVATE -Wall -Wextra -Wpedantic)
endif()
