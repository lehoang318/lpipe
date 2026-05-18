# ============================================================
# Code generation — owned by examples, not top-level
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
# Example executables
# ============================================================

# --- BCM example (Provider of hvac) ---
add_executable(bcm_example bcm_example.cpp)
target_link_libraries(bcm_example PRIVATE lpipe_core)
target_include_directories(bcm_example PRIVATE ${CMAKE_BINARY_DIR}/generated/hvac)
add_dependencies(bcm_example lpipe_gen_hvac)

# --- ESP example (Provider of ego) ---
add_executable(esp_example esp_example.cpp)
target_link_libraries(esp_example PRIVATE lpipe_core)
target_include_directories(esp_example PRIVATE ${CMAKE_BINARY_DIR}/generated/ego)
add_dependencies(esp_example lpipe_gen_ego)

# --- IVI example (Consumer of both hvac and ego) ---
add_executable(ivi_example ivi_example.cpp)
target_link_libraries(ivi_example PRIVATE lpipe_core)
target_include_directories(ivi_example PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(ivi_example lpipe_gen_hvac lpipe_gen_ego)
