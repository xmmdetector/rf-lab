add_library(rflab_sim STATIC
    src/rf_physics.cpp
    src/virtual_bench_server.cpp
    include/rflab/sim/rf_physics.hpp
    include/rflab/sim/virtual_bench.hpp
)
add_library(rflab::sim ALIAS rflab_sim)

target_include_directories(rflab_sim PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_features(rflab_sim PUBLIC cxx_std_20)

target_link_libraries(rflab_sim PUBLIC
    rflab::core
    rflab::cal
)

if(WIN32)
    target_link_libraries(rflab_sim PUBLIC ws2_32)
endif()

if(MSVC)
    target_compile_options(rflab_sim PRIVATE /W4 /permissive-)
else()
    target_compile_options(rflab_sim PRIVATE -Wall -Wextra -Wpedantic)
endif()
