#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"
#include "lpipe/internal.hpp"

#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <thread>
#include <chrono>
#include <memory>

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
// Test 5: hvac AttributeDef constants
// ====================================================================
static void test_hvac_attribute_defs() {
    // temperature: 64 records, record_size=20 (16+4, aligned to 4)
    if (lpipe_gen_hvac::kAttributeDef_temperature.max_records != 64) {
        throw std::runtime_error("temperature max_records mismatch");
    }
    if (lpipe_gen_hvac::kAttributeDef_temperature.record_size != 20) {
        throw std::runtime_error("temperature record_size mismatch: " +
                                  std::to_string(lpipe_gen_hvac::kAttributeDef_temperature.record_size));
    }
    if (std::string(lpipe_gen_hvac::kAttributeDef_temperature.name) != "temperature") {
        throw std::runtime_error("temperature name mismatch");
    }

    // humidity: 64 records, record_size=20
    if (lpipe_gen_hvac::kAttributeDef_humidity.max_records != 64) {
        throw std::runtime_error("humidity max_records mismatch");
    }
    if (lpipe_gen_hvac::kAttributeDef_humidity.record_size != 20) {
        throw std::runtime_error("humidity record_size mismatch");
    }
    if (std::string(lpipe_gen_hvac::kAttributeDef_humidity.name) != "humidity") {
        throw std::runtime_error("humidity name mismatch");
    }

    // air_quality: 64 records, record_size=20 (16 + 4, aligned to 4)
    if (lpipe_gen_hvac::kAttributeDef_air_quality.max_records != 64) {
        throw std::runtime_error("air_quality max_records mismatch");
    }
    if (lpipe_gen_hvac::kAttributeDef_air_quality.record_size != 20) {
        throw std::runtime_error("air_quality record_size mismatch");
    }
    if (std::string(lpipe_gen_hvac::kAttributeDef_air_quality.name) != "air_quality") {
        throw std::runtime_error("air_quality name mismatch");
    }
}

// ====================================================================
// Test 6: ego AttributeDef constants
// ====================================================================
static void test_ego_attribute_defs() {
    // wheel_speeds: 64 records, record_size=32 (16+16, aligned to 4)
    if (lpipe_gen_ego::kAttributeDef_wheel_speeds.max_records != 64) {
        throw std::runtime_error("wheel_speeds max_records mismatch");
    }
    if (lpipe_gen_ego::kAttributeDef_wheel_speeds.record_size != 32) {
        throw std::runtime_error("wheel_speeds record_size mismatch: " +
                                  std::to_string(lpipe_gen_ego::kAttributeDef_wheel_speeds.record_size));
    }
    if (std::string(lpipe_gen_ego::kAttributeDef_wheel_speeds.name) != "wheel_speeds") {
        throw std::runtime_error("wheel_speeds name mismatch");
    }

    // brake_states: 64 records, record_size=20 (16+4, aligned to 1)
    if (lpipe_gen_ego::kAttributeDef_brake_states.max_records != 64) {
        throw std::runtime_error("brake_states max_records mismatch");
    }
    if (lpipe_gen_ego::kAttributeDef_brake_states.record_size != 20) {
        throw std::runtime_error("brake_states record_size mismatch: " +
                                  std::to_string(lpipe_gen_ego::kAttributeDef_brake_states.record_size));
    }
    if (std::string(lpipe_gen_ego::kAttributeDef_brake_states.name) != "brake_states") {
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
//   ShmHeader (64) + AttributeDesc[3] (384) = 448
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
//   ShmHeader (64) + AttributeDesc[2] (256) = 320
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
// Test 12: hvac kAllAttributeDefs array
// ====================================================================
static void test_hvac_all_attribute_defs() {
    if (lpipe_gen_hvac::kAttributeCount != 3) {
        throw std::runtime_error("expected hvac kAttributeCount == 3");
    }
    if (lpipe_gen_hvac::kAllAttributeDefs[0].max_records !=
        lpipe_gen_hvac::kAttributeDef_temperature.max_records) {
        throw std::runtime_error("kAllAttributeDefs[0] mismatch");
    }
    if (lpipe_gen_hvac::kAllAttributeDefs[1].max_records !=
        lpipe_gen_hvac::kAttributeDef_humidity.max_records) {
        throw std::runtime_error("kAllAttributeDefs[1] mismatch");
    }
    if (lpipe_gen_hvac::kAllAttributeDefs[2].max_records !=
        lpipe_gen_hvac::kAttributeDef_air_quality.max_records) {
        throw std::runtime_error("kAllAttributeDefs[2] mismatch");
    }
}

// ====================================================================
// Test 13: hvac kServiceConfig
// ====================================================================
static void test_hvac_service_config() {
    const auto& cfg = lpipe_gen_hvac::kServiceConfig;
    if (cfg.shm_name != lpipe_gen_hvac::kShmName) {
        throw std::runtime_error("kServiceConfig.shm_name mismatch");
    }
    if (cfg.defs != lpipe_gen_hvac::kAllAttributeDefs) {
        throw std::runtime_error("kServiceConfig.defs mismatch");
    }
    if (cfg.count != lpipe_gen_hvac::kAttributeCount) {
        throw std::runtime_error("kServiceConfig.count mismatch");
    }
    if (cfg.total_size != lpipe_gen_hvac::kTotalShmSize) {
        throw std::runtime_error("kServiceConfig.total_size mismatch");
    }
    if (cfg.count != 3) {
        throw std::runtime_error("expected hvac kServiceConfig count == 3");
    }
}

// ====================================================================
// Test 14: ego kServiceConfig
// ====================================================================
static void test_ego_service_config() {
    const auto& cfg = lpipe_gen_ego::kServiceConfig;
    if (cfg.shm_name != lpipe_gen_ego::kShmName) {
        throw std::runtime_error("ego kServiceConfig.shm_name mismatch");
    }
    if (cfg.defs != lpipe_gen_ego::kAllAttributeDefs) {
        throw std::runtime_error("ego kServiceConfig.defs mismatch");
    }
    if (cfg.count != lpipe_gen_ego::kAttributeCount) {
        throw std::runtime_error("ego kServiceConfig.count mismatch");
    }
    if (cfg.total_size != lpipe_gen_ego::kTotalShmSize) {
        throw std::runtime_error("ego kServiceConfig.total_size mismatch");
    }
    if (cfg.count != 2) {
        throw std::runtime_error("expected ego kServiceConfig count == 2");
    }
}

// ====================================================================
// Test 15: ego kAllAttributeDefs array
// ====================================================================
static void test_ego_all_attribute_defs() {
    if (lpipe_gen_ego::kAttributeCount != 2) {
        throw std::runtime_error("expected ego kAttributeCount == 2");
    }
    if (lpipe_gen_ego::kAllAttributeDefs[0].max_records !=
        lpipe_gen_ego::kAttributeDef_wheel_speeds.max_records) {
        throw std::runtime_error("ego kAllAttributeDefs[0] mismatch");
    }
    if (lpipe_gen_ego::kAllAttributeDefs[1].max_records !=
        lpipe_gen_ego::kAttributeDef_brake_states.max_records) {
        throw std::runtime_error("ego kAllAttributeDefs[1] mismatch");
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
// Shm helper for typed wrapper runtime tests
// ====================================================================
static const char* unique_name(const char* prefix) {
    static int counter = 0;
    static char buf[256];
    std::snprintf(buf, sizeof(buf), "/lpipe_test_%s_%d_%d",
                  prefix, static_cast<int>(getpid()), counter++);
    return buf;
}

struct ShmCleanup {
    const char* name;
    explicit ShmCleanup(const char* n) : name(n) {}
    ~ShmCleanup() { if (name && name[0] == '/') shm_unlink(name); }
    ShmCleanup(const ShmCleanup&) = delete;
    ShmCleanup& operator=(const ShmCleanup&) = delete;
};

template<typename T, typename U>
static lpipe::Error read_with_retry(T& ep, uint32_t index, U& data,
                                     int timeout_ms = 5000) {
    auto deadline = std::chrono::steady_clock::now()
                  + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        lpipe::Error err = ep.read(index, data);
        if (err != lpipe::Error::BufferEmpty) return err;
        std::this_thread::yield();
    }
    return lpipe::Error::BufferEmpty;
}

// ====================================================================
// Test 17: Provider write/read
//
// Create Provider from Provider, write and read by name.
// ====================================================================
static void test_typed_provider_write_read() {
    const char* shm_name = unique_name("typed_pr");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed(provider);

    lpipe_gen_hvac::temperature temp{};
    temp.value = 23.5f;
    lpipe::Error err = typed.write_temperature(temp);
    if (err != lpipe::Error::Ok) throw std::runtime_error("typed write_temperature failed");

    lpipe_gen_hvac::temperature rt{};
    uint8_t counter = 0;
    err = typed.read_temperature(rt, nullptr, &counter);
    if (err != lpipe::Error::Ok) throw std::runtime_error("typed read_temperature failed");
    if (rt.value != 23.5f) throw std::runtime_error("typed temperature value mismatch");
    if (counter != 1) throw std::runtime_error("typed temperature counter mismatch");
}

// ====================================================================
// Test 18: Consumer read
//
// Provider writes raw, then Consumer reads.
// ====================================================================
static void test_typed_consumer_read() {
    const char* shm_name = unique_name("typed_cr");
    ShmCleanup _cleanup(shm_name);

    // Fork so Consumer can open existing shm
    int pipefd[2];
    if (pipe(pipefd) != 0) throw std::runtime_error("pipe failed");

    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");

    if (pid == 0) {
        // ---- CHILD: Consumer ----
        close(pipefd[1]);
        char sig;
        if (read(pipefd[0], &sig, 1) != 1) _exit(10);
        close(pipefd[0]);

        lpipe::internal::Consumer consumer(lpipe_gen_hvac::kServiceConfig);
        lpipe_gen_hvac::Consumer typed(consumer);

        lpipe_gen_hvac::temperature rt{};
        lpipe::Error err = read_with_retry(consumer, 0, rt, 5000);
        if (err != lpipe::Error::Ok) { fprintf(stderr, "typed consumer read failed\n"); _exit(1); }
        if (rt.value != 23.5f) { fprintf(stderr, "temp mismatch\n"); _exit(2); }
        _exit(0);
    }

    // ---- PARENT: Provider ----
    close(pipefd[0]);
    {
        lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);

        lpipe_gen_hvac::temperature temp{};
        temp.value = 23.5f;
        provider.write(0, temp);

        char sig = 'G';
        if (write(pipefd[1], &sig, 1) != 1) throw std::runtime_error("parent: pipe write failed");

        int status = 0;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (true) {
            pid_t ret = waitpid(pid, &status, WNOHANG);
            if (ret == pid) break;
            if (ret < 0) throw std::runtime_error("waitpid failed");
            if (std::chrono::steady_clock::now() >= deadline) {
                kill(pid, SIGKILL); waitpid(pid, &status, 0);
                throw std::runtime_error("child timed out");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            throw std::runtime_error("child failed with exit " + std::to_string(WEXITSTATUS(status)));
        }
    }
    close(pipefd[1]);
}

// ====================================================================
// Test 19: Typed wrapper rvalue write
// ====================================================================
static void test_typed_rvalue_write() {
    const char* shm_name = unique_name("typed_rv");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed(provider);

    lpipe_gen_hvac::temperature temp{};
    temp.value = 42.0f;

    // Rvalue overload should compile and work
    lpipe::Error err = typed.write_temperature(std::move(temp));
    if (err != lpipe::Error::Ok) throw std::runtime_error("rvalue write_temperature failed");

    // Verify data was written
    lpipe_gen_hvac::temperature rt{};
    err = typed.read_temperature(rt);
    if (err != lpipe::Error::Ok) throw std::runtime_error("read after rvalue write failed");
    if (rt.value != 42.0f) throw std::runtime_error("data mismatch after rvalue write");
}

// ====================================================================
// Test 20: Multiple attributes in typed wrapper
// ====================================================================
static void test_typed_multiple_attrs() {
    const char* shm_name = unique_name("typed_multi");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed(provider);

    // Write all three attributes
    lpipe_gen_hvac::temperature temp{23.0f};
    lpipe_gen_hvac::humidity hum{60.0f};
    lpipe_gen_hvac::air_quality aq{42};

    if (typed.write_temperature(temp) != lpipe::Error::Ok) throw std::runtime_error("write temp failed");
    if (typed.write_humidity(hum) != lpipe::Error::Ok) throw std::runtime_error("write hum failed");
    if (typed.write_air_quality(aq) != lpipe::Error::Ok) throw std::runtime_error("write aq failed");

    // Read back all three
    lpipe_gen_hvac::temperature rt{};
    lpipe_gen_hvac::humidity rh{};
    lpipe_gen_hvac::air_quality ra{};

    if (typed.read_temperature(rt) != lpipe::Error::Ok) throw std::runtime_error("read temp failed");
    if (typed.read_humidity(rh) != lpipe::Error::Ok) throw std::runtime_error("read hum failed");
    if (typed.read_air_quality(ra) != lpipe::Error::Ok) throw std::runtime_error("read aq failed");

    if (rt.value != 23.0f) throw std::runtime_error("temp value mismatch");
    if (rh.value != 60.0f) throw std::runtime_error("hum value mismatch");
    if (ra.value != 42) throw std::runtime_error("aq value mismatch");
}

// ====================================================================
// Test 21: Typed wrapper index_of integrity
// ====================================================================
static void test_typed_index_of_integrity() {
    const char* shm_name = unique_name("typed_idx");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed(provider);

    // The generated Provider uses indices 0, 1, 2 matching attribute order
    // in hvac.json: temperature=0, humidity=1, air_quality=2
    if (provider.index_of("temperature") != 0) throw std::runtime_error("temperature should be index 0");
    if (provider.index_of("humidity") != 1) throw std::runtime_error("humidity should be index 1");
    if (provider.index_of("air_quality") != 2) throw std::runtime_error("air_quality should be index 2");
}

// ====================================================================
// Iteration 3 — Typed wrapper smart pointer and rvalue write tests
// ====================================================================

// -----------------------------------------------------------------
// Test ua: Consumer read_ptr
// -----------------------------------------------------------------
static void test_typed_consumer_read_ptr() {
    const char* shm_name = unique_name("tcrp");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed_p(provider);

    // Write temperature via provider
    lpipe_gen_hvac::temperature temp{22.5f};
    if (typed_p.write_temperature(temp) != lpipe::Error::Ok) {
        throw std::runtime_error("write_temperature failed");
    }

    // Read via Consumer read_ptr
    lpipe::internal::Consumer consumer(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Consumer typed_c(consumer);

    auto ptr = typed_c.read_temperature_ptr();
    if (!ptr) throw std::runtime_error("Consumer read_temperature_ptr returned nullptr");
    if (ptr->value != 22.5f) throw std::runtime_error("Consumer read_temperature_ptr data mismatch");
}

// -----------------------------------------------------------------
// Test ub: Provider read_ptr
// -----------------------------------------------------------------
static void test_typed_provider_read_ptr() {
    const char* shm_name = unique_name("tprp");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed_p(provider);

    // Write temperature
    lpipe_gen_hvac::temperature temp{30.0f};
    if (typed_p.write_temperature(temp) != lpipe::Error::Ok) {
        throw std::runtime_error("write_temperature failed");
    }

    // Read via Provider read_ptr
    auto ptr = typed_p.read_temperature_ptr();
    if (!ptr) throw std::runtime_error("Provider read_temperature_ptr returned nullptr");
    if (ptr->value != 30.0f) throw std::runtime_error("Provider read_temperature_ptr data mismatch");
}

// -----------------------------------------------------------------
// Test uc: Typed wrapper read_ptr nullptr on empty
// -----------------------------------------------------------------
static void test_typed_read_ptr_nullptr() {
    const char* shm_name = unique_name("trnp");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed_p(provider);

    // No data written — read_ptr should return nullptr
    auto ptr = typed_p.read_temperature_ptr();
    if (ptr) throw std::runtime_error("read_temperature_ptr should return nullptr on empty buffer");
}

// -----------------------------------------------------------------
// Test ud: Typed wrapper read_ptr data match
// -----------------------------------------------------------------
static void test_typed_read_ptr_data() {
    const char* shm_name = unique_name("trpd");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed_p(provider);

    lpipe_gen_hvac::temperature temp{25.5f};
    if (typed_p.write_temperature(temp) != lpipe::Error::Ok) {
        throw std::runtime_error("write_temperature failed");
    }

    auto ptr = typed_p.read_temperature_ptr();
    if (!ptr) throw std::runtime_error("read_temperature_ptr returned nullptr");
    if (ptr->value != 25.5f) throw std::runtime_error("data mismatch: expected 25.5, got " +
                                                       std::to_string(ptr->value));
}

// -----------------------------------------------------------------
// Test ue: Provider rvalue write + read_ptr verification
// -----------------------------------------------------------------
static void test_typed_rvalue_write_and_read_ptr() {
    const char* shm_name = unique_name("trvw");
    ShmCleanup _cleanup(shm_name);

    lpipe::internal::Provider provider(lpipe_gen_hvac::kServiceConfig);
    lpipe_gen_hvac::Provider typed_p(provider);

    // Rvalue write (temporary)
    lpipe::Error err = typed_p.write_temperature(lpipe_gen_hvac::temperature{18.0f});
    if (err != lpipe::Error::Ok) throw std::runtime_error("rvalue write_temperature failed");

    // Verify via read_ptr
    auto ptr = typed_p.read_temperature_ptr();
    if (!ptr) throw std::runtime_error("read_temperature_ptr returned nullptr after rvalue write");
    if (ptr->value != 18.0f) throw std::runtime_error("data mismatch after rvalue write");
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
    TEST("hvac AttributeDef constants")           { test_hvac_attribute_defs(); } ENDTEST();
    TEST("ego AttributeDef constants")            { test_ego_attribute_defs(); } ENDTEST();
    TEST("kShmName constants")                    { test_shm_names(); } ENDTEST();
    TEST("hvac kTotalShmSize")                    { test_hvac_total_shm_size(); } ENDTEST();
    TEST("ego kTotalShmSize")                     { test_ego_total_shm_size(); } ENDTEST();
    TEST("hvac offset consistency")               { test_hvac_offset_consistency(); } ENDTEST();
    TEST("ego offset consistency")                { test_ego_offset_consistency(); } ENDTEST();
    TEST("hvac kAllAttributeDefs")                { test_hvac_all_attribute_defs(); } ENDTEST();
    TEST("ego kAllAttributeDefs")                 { test_ego_all_attribute_defs(); } ENDTEST();
    TEST("hvac kServiceConfig")                   { test_hvac_service_config(); } ENDTEST();
    TEST("ego kServiceConfig")                    { test_ego_service_config(); } ENDTEST();
    TEST("hvac struct instances")                 { test_hvac_struct_instances(); } ENDTEST();
    TEST("ego struct instances")                  { test_ego_struct_instances(); } ENDTEST();
    TEST("Namespace isolation")                   { test_namespace_isolation(); } ENDTEST();

    // Iteration 2 — Typed wrapper tests
    TEST("Provider write/read")              { test_typed_provider_write_read(); } ENDTEST();
    TEST("Consumer read")                    { test_typed_consumer_read(); } ENDTEST();
    TEST("Typed wrapper rvalue write")            { test_typed_rvalue_write(); } ENDTEST();
    TEST("Multiple attributes in typed wrapper")  { test_typed_multiple_attrs(); } ENDTEST();
    TEST("Typed wrapper index_of integrity")      { test_typed_index_of_integrity(); } ENDTEST();

    // Iteration 3 — Typed wrapper smart pointer tests
    TEST("Consumer read_ptr")                { test_typed_consumer_read_ptr(); } ENDTEST();
    TEST("Provider read_ptr")                { test_typed_provider_read_ptr(); } ENDTEST();
    TEST("Typed wrapper read_ptr nullptr")        { test_typed_read_ptr_nullptr(); } ENDTEST();
    TEST("Typed wrapper read_ptr data")           { test_typed_read_ptr_data(); } ENDTEST();
    TEST("Typed rvalue write + read_ptr")         { test_typed_rvalue_write_and_read_ptr(); } ENDTEST();

    fprintf(stderr, "\n%d / %d tests passed\n", g_tests - g_failures, g_tests);

    return g_failures > 0 ? 1 : 0;
}
