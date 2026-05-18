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

# --- Build options ---
option(LPIPE_BUILD_EXAMPLES   "Build example applications" ON)
option(LPIPE_BUILD_TESTS      "Build test suite"           ON)
option(LPIPE_BUILD_BENCHMARKS "Build benchmarks"           OFF)

# --- Shared codegen script path (resolved once at top scope) ---
set(LPIPE_CODEGEN_SCRIPT "${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py")

# --- Reusable code generation function ---
function(lpipe_generate_headers target_name config_json output_dir)
    if(NOT TARGET ${target_name})
        # Use OUTPUT-based custom command for incremental builds
        set(sentinel "${output_dir}/.lpipe_gen_sentinel")
        add_custom_command(
            OUTPUT ${sentinel}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${output_dir}
            COMMAND python3 ${LPIPE_CODEGEN_SCRIPT} ${config_json} ${output_dir}
            COMMAND ${CMAKE_COMMAND} -E touch ${sentinel}
            COMMENT "Generating lpipe headers: ${target_name}"
            DEPENDS
                ${config_json}
                ${CMAKE_SOURCE_DIR}/scripts/lpipe_gen.py
                ${CMAKE_SOURCE_DIR}/scripts/schema.py
                ${CMAKE_SOURCE_DIR}/templates/attribute_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/layout_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/all_hpp.tmpl
                ${CMAKE_SOURCE_DIR}/templates/typed_hpp.tmpl
        )
        add_custom_target(${target_name} DEPENDS ${sentinel})
    endif()
endfunction()

# --- Core library ---
add_library(lpipe_core STATIC
    src/shm.cpp
    src/endpoint.cpp
)
target_include_directories(lpipe_core
    PUBLIC  ${CMAKE_SOURCE_DIR}/include
    INTERFACE ${CMAKE_SOURCE_DIR}/src
)

# Conditionally link librt — only needed on older glibc (<2.17)
include(CheckLibraryExists)
check_library_exists(rt shm_open "" HAVE_RT)
if(HAVE_RT)
    target_link_libraries(lpipe_core PUBLIC rt)
endif()

# --- Examples ---
if(LPIPE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# --- Tests ---
if(LPIPE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# --- Benchmarks ---
if(LPIPE_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
