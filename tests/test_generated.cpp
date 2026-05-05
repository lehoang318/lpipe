#include "lpipe_gen_all.hpp"

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <type_traits>

// -----------------------------------------------------------------
// Test utilities
// -----------------------------------------------------------------
static int g_failures = 0;
static int g_tests    = 0;

#define TEST(name) do { \
    g_tests++; \
    fprintf(stderr, "  Test %d: %s ... ", g_tests, name); \
    try {

#define ENDTEST() \
        fprintf(stderr, "PASSED\n"); \
    } catch (const std::exception& e) { \
        fprintf(stderr, "FAILED: %s\n", e.what()); \
        g_failures++; \
    } catch (...) { \
        fprintf(stderr, "FAILED: unknown exception\n"); \
        g_failures++; \
    } \
} while(0)

// -----------------------------------------------------------------
// Test 1: Verify generated types are standard layout and trivially
//         copyable (compile-time via static_assert in generated headers)
// -----------------------------------------------------------------
static void test_type_traits() {
    // These are compile-time checks; the static_asserts in the generated
    // headers already verify standard_layout and trivially_copyable.
    // We verify C++ sizeof matches Python-computed size at compile time.
    // At runtime we double-check for sanity.
    if (!std::is_standard_layout_v<lpipe_gen::vehicle_state>) {
        throw std::runtime_error("vehicle_state is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen::vehicle_state>) {
        throw std::runtime_error("vehicle_state is not trivially copyable");
    }
    if (!std::is_standard_layout_v<lpipe_gen::diagnostics>) {
        throw std::runtime_error("diagnostics is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen::diagnostics>) {
        throw std::runtime_error("diagnostics is not trivially copyable");
    }
}

// -----------------------------------------------------------------
// Test 2: Verify sizeof matches expectations
// -----------------------------------------------------------------
static void test_struct_sizes() {
    // vehicle_state: float32(4) + uint8(1) + uint32(4) + uint8(1) = 16 (aligned)
    if (sizeof(lpipe_gen::vehicle_state) != 16) {
        throw std::runtime_error("expected sizeof(vehicle_state) == 16, got " +
                                 std::to_string(sizeof(lpipe_gen::vehicle_state)));
    }
    // diagnostics: uint32(4) + uint8(1) + uint8[512](512) = 520 (aligned)
    if (sizeof(lpipe_gen::diagnostics) != 520) {
        throw std::runtime_error("expected sizeof(diagnostics) == 520, got " +
                                 std::to_string(sizeof(lpipe_gen::diagnostics)));
    }
}

// -----------------------------------------------------------------
// Test 3: Verify kInterfaceDef_* constants
// -----------------------------------------------------------------
static void test_interface_defs() {
    // vehicle_state: 64 records, aligned record_size=32, align=4
    if (lpipe_gen::kInterfaceDef_vehicle_state.max_records != 64) {
        throw std::runtime_error("vehicle_state max_records mismatch");
    }
    if (lpipe_gen::kInterfaceDef_vehicle_state.record_size != 32) {
        throw std::runtime_error("vehicle_state record_size mismatch: " +
                                 std::to_string(lpipe_gen::kInterfaceDef_vehicle_state.record_size));
    }
    if (lpipe_gen::kInterfaceDef_vehicle_state.record_align != 4) {
        throw std::runtime_error("vehicle_state record_align mismatch: " +
                                 std::to_string(lpipe_gen::kInterfaceDef_vehicle_state.record_align));
    }
    if (std::string(lpipe_gen::kInterfaceDef_vehicle_state.name) != "vehicle_state") {
        throw std::runtime_error("vehicle_state name mismatch");
    }

    // diagnostics: 128 records, aligned record_size=536, align=4
    if (lpipe_gen::kInterfaceDef_diagnostics.max_records != 128) {
        throw std::runtime_error("diagnostics max_records mismatch");
    }
    if (lpipe_gen::kInterfaceDef_diagnostics.record_size != 536) {
        throw std::runtime_error("diagnostics record_size mismatch: " +
                                 std::to_string(lpipe_gen::kInterfaceDef_diagnostics.record_size));
    }
    if (lpipe_gen::kInterfaceDef_diagnostics.record_align != 4) {
        throw std::runtime_error("diagnostics record_align mismatch: " +
                                 std::to_string(lpipe_gen::kInterfaceDef_diagnostics.record_align));
    }
    if (std::string(lpipe_gen::kInterfaceDef_diagnostics.name) != "diagnostics") {
        throw std::runtime_error("diagnostics name mismatch");
    }
}

// -----------------------------------------------------------------
// Test 4: Verify kTotalShmSize equals expected value for example config
//
// Layout calculation:
//   ShmHeader (64) + InterfaceDesc[2] (256) = 320
//   vehicle_state: buffer=2048, meta=64
//   diagnostics:  buffer=68608, meta=64
//   Total = 320 + 2048 + 64 + 68608 + 64 = 71104
// -----------------------------------------------------------------
static void test_total_shm_size() {
    constexpr uint64_t expected = 71104ULL;
    if (lpipe_gen::kTotalShmSize != expected) {
        throw std::runtime_error("kTotalShmSize mismatch: got " +
                                 std::to_string(lpipe_gen::kTotalShmSize) +
                                 ", expected " + std::to_string(expected));
    }
}

// -----------------------------------------------------------------
// Test 5: Verify offset constants are consistent
// -----------------------------------------------------------------
static void test_offset_constants() {
    // vehicle_state: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen::kOffset_vehicle_state_buffer >= lpipe_gen::kOffset_vehicle_state_meta) {
        throw std::runtime_error("vehicle_state: buffer_offset >= meta_offset");
    }
    if (lpipe_gen::kOffset_vehicle_state_meta >= lpipe_gen::kTotalShmSize) {
        throw std::runtime_error("vehicle_state: meta_offset >= kTotalShmSize");
    }

    // diagnostics: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen::kOffset_diagnostics_buffer >= lpipe_gen::kOffset_diagnostics_meta) {
        throw std::runtime_error("diagnostics: buffer_offset >= meta_offset");
    }
    if (lpipe_gen::kOffset_diagnostics_meta >= lpipe_gen::kTotalShmSize) {
        throw std::runtime_error("diagnostics: meta_offset >= kTotalShmSize");
    }

    // Ensure no overlap: vehicle_state buffer+meta < diagnostics buffer
    // Uses aligned record_size from InterfaceDef (not raw sizeof sums)
    uint64_t vs_buffer_end = lpipe_gen::kOffset_vehicle_state_buffer +
        lpipe_gen::kInterfaceDef_vehicle_state.record_size * 64;
    if (vs_buffer_end > lpipe_gen::kOffset_diagnostics_buffer) {
        throw std::runtime_error("vehicle_state buffer overlaps with diagnostics buffer");
    }

    // Ensure gap-free packing: vehicle_state meta ends exactly at diagnostics buffer start
    if (lpipe_gen::kOffset_vehicle_state_meta + 64 != lpipe_gen::kOffset_diagnostics_buffer) {
        throw std::runtime_error("gap between vehicle_state meta and diagnostics buffer");
    }
    // Ensure diagnostics meta ends exactly at total size
    if (lpipe_gen::kOffset_diagnostics_meta + 64 != lpipe_gen::kTotalShmSize) {
        throw std::runtime_error("gap after diagnostics meta");
    }
}

// -----------------------------------------------------------------
// Test 6: kAllInterfaceDefs array is populated correctly
// -----------------------------------------------------------------
static void test_all_interface_defs() {
    if (lpipe_gen::kInterfaceCount != 2) {
        throw std::runtime_error("expected kInterfaceCount == 2");
    }

    if (lpipe_gen::kAllInterfaceDefs[0].max_records !=
        lpipe_gen::kInterfaceDef_vehicle_state.max_records) {
        throw std::runtime_error("kAllInterfaceDefs[0] mismatch");
    }
    if (lpipe_gen::kAllInterfaceDefs[1].max_records !=
        lpipe_gen::kInterfaceDef_diagnostics.max_records) {
        throw std::runtime_error("kAllInterfaceDefs[1] mismatch");
    }
}

// -----------------------------------------------------------------
// Test 7: Create instances of generated structs and set fields
// -----------------------------------------------------------------
static void test_struct_instances() {
    lpipe_gen::vehicle_state vs{};
    vs.speed_mps = 10.5f;
    vs.gear = 3;
    vs.rpm = 3000;
    vs.flags = 0;

    if (vs.speed_mps != 10.5f) throw std::runtime_error("vehicle_state.speed_mps mismatch");
    if (vs.gear != 3)          throw std::runtime_error("vehicle_state.gear mismatch");
    if (vs.rpm != 3000)        throw std::runtime_error("vehicle_state.rpm mismatch");
    if (vs.flags != 0)         throw std::runtime_error("vehicle_state.flags mismatch");

    lpipe_gen::diagnostics diag{};
    diag.error_code = 0xDEAD;
    diag.severity = 2;
    diag.message[0] = 'H';
    diag.message[1] = 'i';
    diag.message[2] = '\0';

    if (diag.error_code != 0xDEAD) throw std::runtime_error("diagnostics.error_code mismatch");
    if (diag.severity != 2)        throw std::runtime_error("diagnostics.severity mismatch");
    if (diag.message[0] != 'H')    throw std::runtime_error("diagnostics.message[0] mismatch");
}

// -----------------------------------------------------------------
// Main
// -----------------------------------------------------------------
int main() {
    fprintf(stderr, "=== test_generated ===\n");

    TEST("Type traits (standard_layout + trivially_copyable)") { test_type_traits(); } ENDTEST();
    TEST("Struct sizes match Python")                          { test_struct_sizes(); } ENDTEST();
    TEST("InterfaceDef constants")                             { test_interface_defs(); } ENDTEST();
    TEST("kTotalShmSize matches expected value")               { test_total_shm_size(); } ENDTEST();
    TEST("Offset constants consistency")                       { test_offset_constants(); } ENDTEST();
    TEST("kAllInterfaceDefs array")                            { test_all_interface_defs(); } ENDTEST();
    TEST("Create instances and set fields")                    { test_struct_instances(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
