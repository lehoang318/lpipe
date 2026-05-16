# --- BCM example (Owner of hvac) ---
add_executable(bcm_example bcm_example.cpp)
target_link_libraries(bcm_example PRIVATE lpipe_core)
target_include_directories(bcm_example PRIVATE ${CMAKE_BINARY_DIR}/generated/hvac)
add_dependencies(bcm_example generate_lpipe_hvac)

# --- ESP example (Owner of ego) ---
add_executable(esp_example esp_example.cpp)
target_link_libraries(esp_example PRIVATE lpipe_core)
target_include_directories(esp_example PRIVATE ${CMAKE_BINARY_DIR}/generated/ego)
add_dependencies(esp_example generate_lpipe_ego)

# --- IVI example (Reader of both hvac and ego) ---
add_executable(ivi_example ivi_example.cpp)
target_link_libraries(ivi_example PRIVATE lpipe_core)
target_include_directories(ivi_example PRIVATE
    ${CMAKE_BINARY_DIR}/generated/hvac
    ${CMAKE_BINARY_DIR}/generated/ego
)
add_dependencies(ivi_example generate_lpipe_hvac generate_lpipe_ego)
