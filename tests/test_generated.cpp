#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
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

// ====================================================================
// Test 1: hvac type traits
// ====================================================================
static void test_hvac_type_traits() {
    if (!std::is_standard_layout_v<lpipe_gen_hvac::temperature>) {
        throw std::runtime_error("temperature is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen_hvac::temperature>) {
        throw std::runtime_error("temperature is not trivially copyable");
    }
    if (!std::is_standard_layout_v<lpipe_gen_hvac::humidity>) {
        throw std::runtime_error("humidity is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen_hvac::humidity>) {
        throw std::runtime_error("humidity is not trivially copyable");
    }
    if (!std::is_standard_layout_v<lpipe_gen_hvac::air_quality>) {
        throw std::runtime_error("air_quality is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen_hvac::air_quality>) {
        throw std::runtime_error("air_quality is not trivially copyable");
    }
}

// ====================================================================
// Test 2: ego type traits
// ====================================================================
static void test_ego_type_traits() {
    if (!std::is_standard_layout_v<lpipe_gen_ego::wheel_speeds>) {
        throw std::runtime_error("wheel_speeds is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen_ego::wheel_speeds>) {
        throw std::runtime_error("wheel_speeds is not trivially copyable");
    }
    if (!std::is_standard_layout_v<lpipe_gen_ego::brake_states>) {
        throw std::runtime_error("brake_states is not standard layout");
    }
    if (!std::is_trivially_copyable_v<lpipe_gen_ego::brake_states>) {
        throw std::runtime_error("brake_states is not trivially copyable");
    }
}

// ====================================================================
// Test 3: hvac struct sizes
// ====================================================================
static void test_hvac_struct_sizes() {
    if (sizeof(lpipe_gen_hvac::temperature) != 4) {
        throw std::runtime_error("expected sizeof(temperature) == 4, got " +
                                 std::to_string(sizeof(lpipe_gen_hvac::temperature)));
    }
    if (sizeof(lpipe_gen_hvac::humidity) != 4) {
        throw std::runtime_error("expected sizeof(humidity) == 4, got " +
                                 std::to_string(sizeof(lpipe_gen_hvac::humidity)));
    }
    if (sizeof(lpipe_gen_hvac::air_quality) != 4) {
        throw std::runtime_error("expected sizeof(air_quality) == 4, got " +
                                 std::to_string(sizeof(lpipe_gen_hvac::air_quality)));
    }
}

// ====================================================================
// Test 4: ego struct sizes
// ====================================================================
static void test_ego_struct_sizes() {
    if (sizeof(lpipe_gen_ego::wheel_speeds) != 16) {
        throw std::runtime_error("expected sizeof(wheel_speeds) == 16, got " +
                                 std::to_string(sizeof(lpipe_gen_ego::wheel_speeds)));
    }
    if (sizeof(lpipe_gen_ego::brake_states) != 4) {
        throw std::runtime_error("expected sizeof(brake_states) == 4, got " +
                                 std::to_string(sizeof(lpipe_gen_ego::brake_states)));
    }
}

// ====================================================================
// Test 5: hvac InterfaceDef constants
// ====================================================================
static void test_hvac_interface_defs() {
    // temperature: 64 records, record_size=20 (16+4, aligned to 4)
    if (lpipe_gen_hvac::kInterfaceDef_temperature.max_records != 64) {
        throw std::runtime_error("temperature max_records mismatch");
    }
    if (lpipe_gen_hvac::kInterfaceDef_temperature.record_size != 20) {
        throw std::runtime_error("temperature record_size mismatch: " +
                                 std::to_string(lpipe_gen_hvac::kInterfaceDef_temperature.record_size));
    }
    if (std::string(lpipe_gen_hvac::kInterfaceDef_temperature.name) != "temperature") {
        throw std::runtime_error("temperature name mismatch");
    }

    // humidity: 64 records, record_size=20
    if (lpipe_gen_hvac::kInterfaceDef_humidity.max_records != 64) {
        throw std::runtime_error("humidity max_records mismatch");
    }
    if (lpipe_gen_hvac::kInterfaceDef_humidity.record_size != 20) {
        throw std::runtime_error("humidity record_size mismatch");
    }
    if (std::string(lpipe_gen_hvac::kInterfaceDef_humidity.name) != "humidity") {
        throw std::runtime_error("humidity name mismatch");
    }

    // air_quality: 64 records, record_size=20 (16 + 4, aligned to 4)
    if (lpipe_gen_hvac::kInterfaceDef_air_quality.max_records != 64) {
        throw std::runtime_error("air_quality max_records mismatch");
    }
    if (lpipe_gen_hvac::kInterfaceDef_air_quality.record_size != 20) {
        throw std::runtime_error("air_quality record_size mismatch");
    }
    if (std::string(lpipe_gen_hvac::kInterfaceDef_air_quality.name) != "air_quality") {
        throw std::runtime_error("air_quality name mismatch");
    }
}

// ====================================================================
// Test 6: ego InterfaceDef constants
// ====================================================================
static void test_ego_interface_defs() {
    // wheel_speeds: 64 records, record_size=32 (16+16, aligned to 4)
    if (lpipe_gen_ego::kInterfaceDef_wheel_speeds.max_records != 64) {
        throw std::runtime_error("wheel_speeds max_records mismatch");
    }
    if (lpipe_gen_ego::kInterfaceDef_wheel_speeds.record_size != 32) {
        throw std::runtime_error("wheel_speeds record_size mismatch: " +
                                 std::to_string(lpipe_gen_ego::kInterfaceDef_wheel_speeds.record_size));
    }
    if (std::string(lpipe_gen_ego::kInterfaceDef_wheel_speeds.name) != "wheel_speeds") {
        throw std::runtime_error("wheel_speeds name mismatch");
    }

    // brake_states: 64 records, record_size=20 (16+4, aligned to 1)
    if (lpipe_gen_ego::kInterfaceDef_brake_states.max_records != 64) {
        throw std::runtime_error("brake_states max_records mismatch");
    }
    if (lpipe_gen_ego::kInterfaceDef_brake_states.record_size != 20) {
        throw std::runtime_error("brake_states record_size mismatch: " +
                                 std::to_string(lpipe_gen_ego::kInterfaceDef_brake_states.record_size));
    }
    if (std::string(lpipe_gen_ego::kInterfaceDef_brake_states.name) != "brake_states") {
        throw std::runtime_error("brake_states name mismatch");
    }
}

// ====================================================================
// Test 7: kShmName constants
// ====================================================================
static void test_shm_names() {
    if (std::string(lpipe_gen_hvac::kShmName) != "/lpipe_hvac") {
        throw std::runtime_error("hvac kShmName mismatch: " +
                                 std::string(lpipe_gen_hvac::kShmName));
    }
    if (std::string(lpipe_gen_ego::kShmName) != "/lpipe_ego") {
        throw std::runtime_error("ego kShmName mismatch: " +
                                 std::string(lpipe_gen_ego::kShmName));
    }
}

// ====================================================================
// Test 8: hvac kTotalShmSize
//
// Layout calculation:
//   ShmHeader (64) + InterfaceDesc[3] (384) = 448
//   temperature: buffer=1280, meta=64
//   humidity:    buffer=1280, meta=64
//   air_quality: buffer=1280, meta=64
//   Total = 64 + 384 + 1280 + 64 + 1280 + 64 + 1280 + 64 = 4480
// ====================================================================
static void test_hvac_total_shm_size() {
    constexpr uint64_t expected = 4480ULL;
    if (lpipe_gen_hvac::kTotalShmSize != expected) {
        throw std::runtime_error("hvac kTotalShmSize mismatch: got " +
                                 std::to_string(lpipe_gen_hvac::kTotalShmSize) +
                                 ", expected " + std::to_string(expected));
    }
}

// ====================================================================
// Test 9: ego kTotalShmSize
//
// Layout calculation:
//   ShmHeader (64) + InterfaceDesc[2] (256) = 320
//   wheel_speeds:  buffer=2048, meta=64
//   brake_states:  buffer=1280, meta=64
//   Total = 64 + 256 + 2048 + 64 + 1280 + 64 = 3776
// ====================================================================
static void test_ego_total_shm_size() {
    constexpr uint64_t expected = 3776ULL;
    if (lpipe_gen_ego::kTotalShmSize != expected) {
        throw std::runtime_error("ego kTotalShmSize mismatch: got " +
                                 std::to_string(lpipe_gen_ego::kTotalShmSize) +
                                 ", expected " + std::to_string(expected));
    }
}

// ====================================================================
// Test 10: hvac offset consistency
// ====================================================================
static void test_hvac_offset_consistency() {
    // temperature: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen_hvac::kOffset_temperature_buffer >= lpipe_gen_hvac::kOffset_temperature_meta) {
        throw std::runtime_error("temperature: buffer_offset >= meta_offset");
    }
    if (lpipe_gen_hvac::kOffset_temperature_meta >= lpipe_gen_hvac::kTotalShmSize) {
        throw std::runtime_error("temperature: meta_offset >= kTotalShmSize");
    }

    // humidity: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen_hvac::kOffset_humidity_buffer >= lpipe_gen_hvac::kOffset_humidity_meta) {
        throw std::runtime_error("humidity: buffer_offset >= meta_offset");
    }
    if (lpipe_gen_hvac::kOffset_humidity_meta >= lpipe_gen_hvac::kTotalShmSize) {
        throw std::runtime_error("humidity: meta_offset >= kTotalShmSize");
    }

    // air_quality: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen_hvac::kOffset_air_quality_buffer >= lpipe_gen_hvac::kOffset_air_quality_meta) {
        throw std::runtime_error("air_quality: buffer_offset >= meta_offset");
    }
    if (lpipe_gen_hvac::kOffset_air_quality_meta >= lpipe_gen_hvac::kTotalShmSize) {
        throw std::runtime_error("air_quality: meta_offset >= kTotalShmSize");
    }

    // Ensure gap-free packing: each meta ends exactly at the next buffer start
    uint64_t temp_buffer_end = lpipe_gen_hvac::kOffset_temperature_buffer +
        static_cast<uint64_t>(lpipe_gen_hvac::kRecordSize_temperature) * 64;
    if (temp_buffer_end != lpipe_gen_hvac::kOffset_temperature_meta) {
        throw std::runtime_error("gap between temperature buffer end and meta: end=" +
                                 std::to_string(temp_buffer_end) +
                                 " meta=" + std::to_string(lpipe_gen_hvac::kOffset_temperature_meta));
    }
    if (lpipe_gen_hvac::kOffset_temperature_meta + 64 != lpipe_gen_hvac::kOffset_humidity_buffer) {
        throw std::runtime_error("gap between temperature meta and humidity buffer");
    }

    uint64_t hum_buffer_end = lpipe_gen_hvac::kOffset_humidity_buffer +
        static_cast<uint64_t>(lpipe_gen_hvac::kRecordSize_humidity) * 64;
    if (hum_buffer_end != lpipe_gen_hvac::kOffset_humidity_meta) {
        throw std::runtime_error("gap between humidity buffer and meta");
    }
    if (lpipe_gen_hvac::kOffset_humidity_meta + 64 != lpipe_gen_hvac::kOffset_air_quality_buffer) {
        throw std::runtime_error("gap between humidity meta and air_quality buffer");
    }

    uint64_t aq_buffer_end = lpipe_gen_hvac::kOffset_air_quality_buffer +
        static_cast<uint64_t>(lpipe_gen_hvac::kRecordSize_air_quality) * 64;
    if (aq_buffer_end != lpipe_gen_hvac::kOffset_air_quality_meta) {
        throw std::runtime_error("gap between air_quality buffer and meta");
    }
    if (lpipe_gen_hvac::kOffset_air_quality_meta + 64 != lpipe_gen_hvac::kTotalShmSize) {
        throw std::runtime_error("gap after air_quality meta");
    }
}

// ====================================================================
// Test 11: ego offset consistency
// ====================================================================
static void test_ego_offset_consistency() {
    // wheel_speeds: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen_ego::kOffset_wheel_speeds_buffer >= lpipe_gen_ego::kOffset_wheel_speeds_meta) {
        throw std::runtime_error("wheel_speeds: buffer_offset >= meta_offset");
    }
    if (lpipe_gen_ego::kOffset_wheel_speeds_meta >= lpipe_gen_ego::kTotalShmSize) {
        throw std::runtime_error("wheel_speeds: meta_offset >= kTotalShmSize");
    }

    // brake_states: buffer_offset < meta_offset < kTotalShmSize
    if (lpipe_gen_ego::kOffset_brake_states_buffer >= lpipe_gen_ego::kOffset_brake_states_meta) {
        throw std::runtime_error("brake_states: buffer_offset >= meta_offset");
    }
    if (lpipe_gen_ego::kOffset_brake_states_meta >= lpipe_gen_ego::kTotalShmSize) {
        throw std::runtime_error("brake_states: meta_offset >= kTotalShmSize");
    }

    // Ensure gap-free packing
    uint64_t ws_buffer_end = lpipe_gen_ego::kOffset_wheel_speeds_buffer +
        static_cast<uint64_t>(lpipe_gen_ego::kRecordSize_wheel_speeds) * 64;
    if (ws_buffer_end != lpipe_gen_ego::kOffset_wheel_speeds_meta) {
        throw std::runtime_error("gap between wheel_speeds buffer and meta");
    }
    if (lpipe_gen_ego::kOffset_wheel_speeds_meta + 64 != lpipe_gen_ego::kOffset_brake_states_buffer) {
        throw std::runtime_error("gap between wheel_speeds meta and brake_states buffer");
    }

    uint64_t bs_buffer_end = lpipe_gen_ego::kOffset_brake_states_buffer +
        static_cast<uint64_t>(lpipe_gen_ego::kRecordSize_brake_states) * 64;
    if (bs_buffer_end != lpipe_gen_ego::kOffset_brake_states_meta) {
        throw std::runtime_error("gap between brake_states buffer and meta");
    }
    if (lpipe_gen_ego::kOffset_brake_states_meta + 64 != lpipe_gen_ego::kTotalShmSize) {
        throw std::runtime_error("gap after brake_states meta");
    }
}

// ====================================================================
// Test 12: hvac kAllInterfaceDefs array
// ====================================================================
static void test_hvac_all_interface_defs() {
    if (lpipe_gen_hvac::kInterfaceCount != 3) {
        throw std::runtime_error("expected hvac kInterfaceCount == 3");
    }
    if (lpipe_gen_hvac::kAllInterfaceDefs[0].max_records !=
        lpipe_gen_hvac::kInterfaceDef_temperature.max_records) {
        throw std::runtime_error("kAllInterfaceDefs[0] mismatch");
    }
    if (lpipe_gen_hvac::kAllInterfaceDefs[1].max_records !=
        lpipe_gen_hvac::kInterfaceDef_humidity.max_records) {
        throw std::runtime_error("kAllInterfaceDefs[1] mismatch");
    }
    if (lpipe_gen_hvac::kAllInterfaceDefs[2].max_records !=
        lpipe_gen_hvac::kInterfaceDef_air_quality.max_records) {
        throw std::runtime_error("kAllInterfaceDefs[2] mismatch");
    }
}

// ====================================================================
// Test 13: ego kAllInterfaceDefs array
// ====================================================================
static void test_ego_all_interface_defs() {
    if (lpipe_gen_ego::kInterfaceCount != 2) {
        throw std::runtime_error("expected ego kInterfaceCount == 2");
    }
    if (lpipe_gen_ego::kAllInterfaceDefs[0].max_records !=
        lpipe_gen_ego::kInterfaceDef_wheel_speeds.max_records) {
        throw std::runtime_error("ego kAllInterfaceDefs[0] mismatch");
    }
    if (lpipe_gen_ego::kAllInterfaceDefs[1].max_records !=
        lpipe_gen_ego::kInterfaceDef_brake_states.max_records) {
        throw std::runtime_error("ego kAllInterfaceDefs[1] mismatch");
    }
}

// ====================================================================
// Test 14: hvac struct instance creation and field access
// ====================================================================
static void test_hvac_struct_instances() {
    lpipe_gen_hvac::temperature temp{};
    temp.value = 23.5f;
    if (temp.value != 23.5f) {
        throw std::runtime_error("temperature.value mismatch");
    }

    lpipe_gen_hvac::humidity hum{};
    hum.value = 65.0f;
    if (hum.value != 65.0f) {
        throw std::runtime_error("humidity.value mismatch");
    }

    lpipe_gen_hvac::air_quality aq{};
    aq.value = 42;
    if (aq.value != 42) {
        throw std::runtime_error("air_quality.value mismatch");
    }
}

// ====================================================================
// Test 15: ego struct instance creation and field access
// ====================================================================
static void test_ego_struct_instances() {
    lpipe_gen_ego::wheel_speeds ws{};
    ws.fl = 1.0f;
    ws.fr = 2.0f;
    ws.rl = 3.0f;
    ws.rr = 4.0f;
    if (ws.fl != 1.0f) throw std::runtime_error("wheel_speeds.fl mismatch");
    if (ws.fr != 2.0f) throw std::runtime_error("wheel_speeds.fr mismatch");
    if (ws.rl != 3.0f) throw std::runtime_error("wheel_speeds.rl mismatch");
    if (ws.rr != 4.0f) throw std::runtime_error("wheel_speeds.rr mismatch");

    lpipe_gen_ego::brake_states bs{};
    bs.fl = 10;
    bs.fr = 20;
    bs.rl = 30;
    bs.rr = 40;
    if (bs.fl != 10) throw std::runtime_error("brake_states.fl mismatch");
    if (bs.fr != 20) throw std::runtime_error("brake_states.fr mismatch");
    if (bs.rl != 30) throw std::runtime_error("brake_states.rl mismatch");
    if (bs.rr != 40) throw std::runtime_error("brake_states.rr mismatch");
}

// ====================================================================
// Test 16: Namespace isolation
// ====================================================================
static void test_namespace_isolation() {
    // Verify types from different namespaces are distinct.
    // This is a compile-time check — if the code compiles, it passes.
    lpipe_gen_hvac::temperature ht{};
    lpipe_gen_ego::wheel_speeds ew{};
    ht.value = 1.0f;
    ew.fl = 2.0f;
    if (ht.value != 1.0f) throw std::runtime_error("hvac temp value wrong");
    if (ew.fl != 2.0f) throw std::runtime_error("ego wheel fl wrong");
}

// ====================================================================
// Main
// ====================================================================
int main() {
    fprintf(stderr, "=== test_generated ===\n");

    TEST("hvac type traits")                      { test_hvac_type_traits(); } ENDTEST();
    TEST("ego type traits")                       { test_ego_type_traits(); } ENDTEST();
    TEST("hvac struct sizes")                     { test_hvac_struct_sizes(); } ENDTEST();
    TEST("ego struct sizes")                      { test_ego_struct_sizes(); } ENDTEST();
    TEST("hvac InterfaceDef constants")           { test_hvac_interface_defs(); } ENDTEST();
    TEST("ego InterfaceDef constants")            { test_ego_interface_defs(); } ENDTEST();
    TEST("kShmName constants")                    { test_shm_names(); } ENDTEST();
    TEST("hvac kTotalShmSize")                    { test_hvac_total_shm_size(); } ENDTEST();
    TEST("ego kTotalShmSize")                     { test_ego_total_shm_size(); } ENDTEST();
    TEST("hvac offset consistency")               { test_hvac_offset_consistency(); } ENDTEST();
    TEST("ego offset consistency")                { test_ego_offset_consistency(); } ENDTEST();
    TEST("hvac kAllInterfaceDefs")                { test_hvac_all_interface_defs(); } ENDTEST();
    TEST("ego kAllInterfaceDefs")                 { test_ego_all_interface_defs(); } ENDTEST();
    TEST("hvac struct instances")                 { test_hvac_struct_instances(); } ENDTEST();
    TEST("ego struct instances")                  { test_ego_struct_instances(); } ENDTEST();
    TEST("Namespace isolation")                   { test_namespace_isolation(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
