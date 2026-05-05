# Benchmarks — only built when LPIPE_BUILD_BENCHMARKS=ON

add_executable(bench_latency bench_latency.cpp)
target_link_libraries(bench_latency PRIVATE lpipe_core)
add_dependencies(bench_latency generate_lpipe)

add_executable(bench_throughput bench_throughput.cpp)
target_link_libraries(bench_throughput PRIVATE lpipe_core)
add_dependencies(bench_throughput generate_lpipe)
