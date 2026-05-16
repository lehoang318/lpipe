cmake_minimum_required(VERSION 3.25)
project(lpipe VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Compiler flags ---
add_compile_options(-Wall -Wextra -Wpedantic)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-O3 -DNDEBUG -march=native)
endif()

# --- Code generation for hvac config ---
add_custom_target(generate_lpipe_hvac ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated/hvac
    COMMAND python3 ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_SOURCE_DIR}/config/hvac.json
            ${CMAKE_BINARY_DIR}/generated/hvac
    COMMENT "Generating lpipe interface headers for hvac..."
    DEPENDS
        ${CMAKE_SOURCE_DIR}/config/hvac.json
        ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
        ${CMAKE_SOURCE_DIR}/scripts/schema.py
        ${CMAKE_SOURCE_DIR}/templates/interface_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
)

# --- Code generation for ego config ---
add_custom_target(generate_lpipe_ego ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/generated/ego
    COMMAND python3 ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
            ${CMAKE_SOURCE_DIR}/config/ego.json
            ${CMAKE_BINARY_DIR}/generated/ego
    COMMENT "Generating lpipe interface headers for ego..."
    DEPENDS
        ${CMAKE_SOURCE_DIR}/config/ego.json
        ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
        ${CMAKE_SOURCE_DIR}/scripts/schema.py
        ${CMAKE_SOURCE_DIR}/templates/interface_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
        ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
)

# --- Core library ---
add_subdirectory(src)

# --- Examples ---
add_subdirectory(examples)

# --- Tests ---
enable_testing()
add_subdirectory(tests)

# --- Benchmarks ---
option(LPIPE_BUILD_BENCHMARKS "Build benchmarks" OFF)
if(LPIPE_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
