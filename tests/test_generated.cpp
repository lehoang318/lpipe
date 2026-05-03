#include "test_common.hpp"
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"
#include <cstring>

using namespace lpipe;

TEST(generated_struct_size) {
    // vehicle_state: float(4) + uint8(1) + uint32(4) + uint8(1) = 10
    // aligned to 4 -> 12? Actually alignment of float and uint32 is 4.
    // Layout: float speed_mps (4), uint8 gear (1), padding (3), uint32 rpm (4), uint8 flags (1), padding (3)
    // So sizeof should be 16. The test should assert the actual computed size.
    ASSERT_EQ(sizeof(lpipe_gen::VehicleState), 16u);
}

TEST(generated_write_read) {
    const char* name = "/lpipe_test_generated";
    SharedMemory::Unlink(name);
    LpipeContext sender;
    ASSERT_TRUE(sender.InitializeSender(name, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));
    auto sbuf = sender.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    ASSERT_TRUE(sbuf);
    lpipe_gen::VehicleState out{};
    out.speed_mps = 55.5f;
    out.gear = 3;
    out.rpm = 3500;
    out.flags = 0xAB;
    ASSERT_EQ(sbuf.Write(out), Error::Ok);
    LpipeContext receiver;
    ASSERT_TRUE(receiver.InitializeReceiver(name));
    auto rbuf = receiver.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    ASSERT_TRUE(rbuf);
    lpipe_gen::VehicleState in{};
    uint8_t counter = 0;
    uint64_t ts = 0;
    ASSERT_EQ(rbuf.Read(in, &counter, &ts), Error::Ok);
    ASSERT_EQ(in.speed_mps, 55.5f);
    ASSERT_EQ(in.gear, 3u);
    ASSERT_EQ(in.rpm, 3500u);
    ASSERT_EQ(in.flags, 0xABu);
    ASSERT_EQ(counter, 0u);
    ASSERT_TRUE(ts > 0);
    SharedMemory::Unlink(name);
}

TEST(generated_diagnostics_bytes) {
    const char* name = "/lpipe_test_diagnostics";
    SharedMemory::Unlink(name);
    LpipeContext sender;
    ASSERT_TRUE(sender.InitializeSender(name, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));
    auto sbuf = sender.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
    ASSERT_TRUE(sbuf);
    lpipe_gen::Diagnostics out{};
    out.error_code = -42;
    out.severity = 2;
    for (int i = 0; i < 32; ++i) out.payload[i] = static_cast<uint8_t>(i);
    ASSERT_EQ(sbuf.Write(out), Error::Ok);
    LpipeContext receiver;
    ASSERT_TRUE(receiver.InitializeReceiver(name));
    auto rbuf = receiver.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
    ASSERT_TRUE(rbuf);
    lpipe_gen::Diagnostics in{};
    ASSERT_EQ(rbuf.Read(in), Error::Ok);
    ASSERT_EQ(in.error_code, -42);
    ASSERT_EQ(in.severity, 2u);
    for (int i = 0; i < 32; ++i) {
        ASSERT_EQ(in.payload[i], static_cast<uint8_t>(i));
    }
    SharedMemory::Unlink(name);
}

int main() {
    std::cout << "test_generated\n";
    RUN_TEST(generated_struct_size);
    RUN_TEST(generated_write_read);
    RUN_TEST(generated_diagnostics_bytes);
    std::cout << "All tests passed.\n";
    return 0;
}
