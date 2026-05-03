#include "test_common.hpp"
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"
#include <unistd.h>
#include <sys/wait.h>
#include <cstring>
#include <sched.h>

using namespace lpipe;

constexpr int kNumMessages = 100000;
const char* kShmName = "/lpipe_integration_test";

// NOTE: Both integration sub-tests intentionally use the full multi-interface layout
// (lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces) even though each test exercises
// only a single interface. This is a design decision: the sender always initializes
// the complete layout defined in config.json.

TEST(integration_vehicle_state) {
    SharedMemory::Unlink(kShmName);
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    int handshake[2];
    ASSERT_EQ(pipe(handshake), 0);

    // Initialize sender BEFORE fork so child inherits the mapping
    LpipeContext ctx;
    ASSERT_TRUE(ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        // Child = receiver
        close(pipefd[0]);
        close(handshake[1]);
        // Wait for parent to signal that initialization is complete
        uint8_t ready = 0;
        ssize_t n = read(handshake[0], &ready, 1);
        if (n != 1 || ready != 1) {
            uint8_t result = 1;
            ssize_t wr = write(pipefd[1], &result, 1);
            (void)wr;
            close(pipefd[1]);
            close(handshake[0]);
            _exit(1);
        }
        close(handshake[0]);
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        ASSERT_TRUE(buf);
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;
        while (received < kNumMessages) {
            lpipe_gen::VehicleState state;
            uint8_t counter = 0;
            auto e = buf.Read(state, &counter, nullptr);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                if (state.speed_mps != static_cast<float>(received) * 0.5f) {
                    failed = true;
                    break;
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }
        uint8_t result = failed ? 2 : 0;
        ssize_t wr = write(pipefd[1], &result, 1);
        (void)wr;
        close(pipefd[1]);
        _exit(0);
    } else {
        // Parent = sender
        close(pipefd[1]);
        close(handshake[0]);
        // Signal child that sender initialization is complete
        uint8_t ready = 1;
        ssize_t wr = write(handshake[1], &ready, 1);
        (void)wr;
        close(handshake[1]);

        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::VehicleState state{};
            state.speed_mps = static_cast<float>(i) * 0.5f;
            state.gear = static_cast<uint8_t>((i % 6) + 1);
            state.rpm = 1000 + static_cast<uint32_t>(i * 10);
            state.flags = 0x01;
            Error e;
            while ((e = buf.TryWrite(state)) == Error::Busy) {
                sched_yield();
            }
            ASSERT_EQ(e, Error::Ok);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        uint8_t child_result = 255;
        ssize_t n = read(pipefd[0], &child_result, 1);
        ASSERT_EQ(n, 1);
        ASSERT_EQ(child_result, 0u);
        close(pipefd[0]);
        SharedMemory::Unlink(kShmName);
    }
}

TEST(integration_diagnostics) {
    SharedMemory::Unlink(kShmName);
    int pipefd[2];
    ASSERT_EQ(pipe(pipefd), 0);
    int handshake[2];
    ASSERT_EQ(pipe(handshake), 0);

    // Initialize sender BEFORE fork so child inherits the mapping
    LpipeContext ctx;
    ASSERT_TRUE(ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces));

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        close(handshake[1]);
        // Wait for parent to signal that initialization is complete
        uint8_t ready = 0;
        ssize_t n = read(handshake[0], &ready, 1);
        if (n != 1 || ready != 1) {
            uint8_t result = 1;
            ssize_t wr = write(pipefd[1], &result, 1);
            (void)wr;
            close(pipefd[1]);
            close(handshake[0]);
            _exit(1);
        }
        close(handshake[0]);
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
        ASSERT_TRUE(buf);
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;
        while (received < kNumMessages) {
            lpipe_gen::Diagnostics diag;
            uint8_t counter = 0;
            auto e = buf.Read(diag, &counter, nullptr);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                if (diag.error_code != -received) {
                    failed = true;
                    break;
                }
                if (diag.payload[0] != static_cast<uint8_t>(received & 0xFF)) {
                    failed = true;
                    break;
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }
        uint8_t result = failed ? 2 : 0;
        ssize_t wr = write(pipefd[1], &result, 1);
        (void)wr;
        close(pipefd[1]);
        _exit(0);
    } else {
        close(pipefd[1]);
        close(handshake[0]);
        // Signal child that sender initialization is complete
        uint8_t ready = 1;
        ssize_t wr = write(handshake[1], &ready, 1);
        (void)wr;
        close(handshake[1]);

        auto buf = ctx.OpenTypedBuffer<lpipe_gen::Diagnostics>("diagnostics");
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::Diagnostics diag{};
            diag.error_code = -i;
            diag.severity = static_cast<uint8_t>(i % 4);
            for (int j = 0; j < 32; ++j) {
                diag.payload[j] = static_cast<uint8_t>((i + j) & 0xFF);
            }
            Error e;
            while ((e = buf.TryWrite(diag)) == Error::Busy) {
                sched_yield();
            }
            ASSERT_EQ(e, Error::Ok);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        uint8_t child_result = 255;
        ssize_t n = read(pipefd[0], &child_result, 1);
        ASSERT_EQ(n, 1);
        ASSERT_EQ(child_result, 0u);
        close(pipefd[0]);
        SharedMemory::Unlink(kShmName);
    }
}

int main() {
    std::cout << "integration_test\n";
    RUN_TEST(integration_vehicle_state);
    RUN_TEST(integration_diagnostics);
    std::cout << "All integration tests passed.\n";
    return 0;
}
