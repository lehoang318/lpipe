cmake_minimum_required(VERSION 3.25)
project(lpipe LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Default to Release build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")

# Python for code generation
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

# Code generation setup
set(LPIPE_JSON_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/examples/config.json")
set(LPIPE_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY ${LPIPE_GEN_DIR})

set(LPIPE_GEN_OUTPUTS
    ${LPIPE_GEN_DIR}/lpipe_gen_vehicle_state.hpp
    ${LPIPE_GEN_DIR}/lpipe_gen_diagnostics.hpp
    ${LPIPE_GEN_DIR}/lpipe_gen_all.hpp
    ${LPIPE_GEN_DIR}/lpipe_gen_layout.hpp
)

add_custom_command(
    OUTPUT ${LPIPE_GEN_OUTPUTS}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/lpipe_gen.py
            -i ${LPIPE_JSON_CONFIG}
            -o ${LPIPE_GEN_DIR}
    DEPENDS ${LPIPE_JSON_CONFIG} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_CURRENT_SOURCE_DIR}/scripts/validate.py
            ${CMAKE_CURRENT_SOURCE_DIR}/templates/interface.hpp.in
    COMMENT "Generating lpipe headers from ${LPIPE_JSON_CONFIG}"
)

add_custom_target(lpipe_generate DEPENDS ${LPIPE_GEN_OUTPUTS})

# Core library
add_library(lpipe_core STATIC
    src/shm.cpp
    src/sync.cpp
    src/circular_buffer.cpp
    src/lpipe.cpp
)
target_include_directories(lpipe_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${LPIPE_GEN_DIR}>
    $<INSTALL_INTERFACE:include>
)
target_compile_options(lpipe_core PRIVATE -Wall -Wextra -Wpedantic)
# pthread needed for std::thread in tests; library itself does not require it
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# Tests
enable_testing()

add_executable(test_shm tests/test_shm.cpp)
target_link_libraries(test_shm PRIVATE lpipe_core)
add_test(NAME test_shm COMMAND test_shm)

add_executable(test_sync tests/test_sync.cpp)
target_link_libraries(test_sync PRIVATE lpipe_core Threads::Threads)
add_test(NAME test_sync COMMAND test_sync)

add_executable(test_circular_buffer tests/test_circular_buffer.cpp)
target_link_libraries(test_circular_buffer PRIVATE lpipe_core)
add_test(NAME test_circular_buffer COMMAND test_circular_buffer)

# Python validation tests
add_test(NAME test_validate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_validate.py)

# Generated code test
add_executable(test_generated tests/test_generated.cpp)
add_dependencies(test_generated lpipe_generate)
target_link_libraries(test_generated PRIVATE lpipe_core)
add_test(NAME test_generated COMMAND test_generated)

# Examples
add_executable(example_sender examples/example_sender.cpp)
add_executable(example_receiver examples/example_receiver.cpp)
add_dependencies(example_sender lpipe_generate)
add_dependencies(example_receiver lpipe_generate)
target_link_libraries(example_sender PRIVATE lpipe_core)
target_link_libraries(example_receiver PRIVATE lpipe_core)

# Integration test (fork-based multi-process)
add_executable(integration_test tests/integration_test.cpp)
add_dependencies(integration_test lpipe_generate)
target_link_libraries(integration_test PRIVATE lpipe_core Threads::Threads)
add_test(NAME integration_test COMMAND integration_test)

# Performance benchmark (standalone, not a ctest test by default)
add_executable(benchmark tests/benchmark.cpp)
add_dependencies(benchmark lpipe_generate)
target_link_libraries(benchmark PRIVATE lpipe_core Threads::Threads)
