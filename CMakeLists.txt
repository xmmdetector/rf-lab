cmake_minimum_required(VERSION 3.24)
project(rf_lab VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

if(MSVC)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    add_compile_options(/utf-8 /EHsc /bigobj)
    add_link_options($<$<CONFIG:Release>:/PDBALTPATH:%_PDB%>)
endif()

option(RFLAB_BUILD_TESTS "Build Catch2 automated tests" ON)
option(RFLAB_BUILD_EXAMPLES "Build C SDK external plugin example" ON)

include(cmake/Dependencies.cmake)

# Core libraries (auto-registered as waves complete)
foreach(_lib rflab-core rflab-transport rflab-cal rflab-drivers rflab-engine rflab-sim rflab-ffi)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/libs/${_lib}/CMakeLists.txt")
        add_subdirectory("libs/${_lib}")
    endif()
endforeach()

# Applications
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/rflab-cli/CMakeLists.txt")
    add_subdirectory("apps/rflab-cli")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/rflab-server/CMakeLists.txt")
    add_subdirectory("apps/rflab-server")
endif()

# External C Plugin SDK Example
if(RFLAB_BUILD_EXAMPLES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/examples/CMakeLists.txt")
    add_subdirectory("sdk/examples")
endif()

# Automated Test Suite
if(RFLAB_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory("tests")
endif()
