add_library(rflab_transport STATIC
    src/visa_transport.cpp
    src/tcp_scpi_transport.cpp
    src/hislip_transport.cpp
    src/pxi_dll_transport.cpp
    src/discovery.cpp
)

add_library(rflab::transport ALIAS rflab_transport)

target_include_directories(rflab_transport
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(rflab_transport PUBLIC cxx_std_20)

target_link_libraries(rflab_transport
    PUBLIC
        rflab::core
)

if(WIN32)
    target_link_libraries(rflab_transport PUBLIC ws2_32)
    target_compile_definitions(rflab_transport
        PRIVATE
            WIN32_LEAN_AND_MEAN
            NOMINMAX
    )
endif()

if(MSVC)
    target_compile_options(rflab_transport PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_transport PRIVATE -Wall -Wextra -Wpedantic)
endif()
