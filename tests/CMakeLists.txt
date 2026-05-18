function(add_lpipe_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE lpipe_core)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# ============================================================
# Code generation — tests are self-contained
# ============================================================
lpipe_generate_headers(lpipe_gen_hvac
    ${CMAKE_SOURCE_DIR}/examples/config/hvac.json
    ${CMAKE_BINARY_DIR}/generated/hvac
)
lpipe_generate_headers(lpipe_gen_ego
    ${CMAKE_SOURCE_DIR}/examples/config/ego.json
    ${CMAKE_BINARY_DIR}/generated/ego
)

# ============================================================
# Test targets
# ============================================================

# Tests that don't need generated headers
add_lpipe_test(test_shm)
add_lpipe_test(test_circular_buffer)

# test_generated needs BOTH hvac and ego generated headers
add_executable(test_generated test_generated.cpp)
target_link_libraries(test_generated PRIVATE lpipe_core)
target_include_directories(test_generated PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(test_generated lpipe_gen_hvac lpipe_gen_ego)
add_test(NAME test_generated COMMAND test_generated)

# test_integration needs hvac generated headers
add_executable(test_integration test_integration.cpp)
target_link_libraries(test_integration PRIVATE lpipe_core)
target_include_directories(test_integration PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
)
add_dependencies(test_integration lpipe_gen_hvac)
add_test(NAME test_integration COMMAND test_integration)
