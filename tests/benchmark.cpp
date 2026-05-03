#include <iostream>
#include <iomanip>
#include <vector>
#include <algorithm>
#include <numeric>
#include <unistd.h>
#include <sys/wait.h>
#include <sched.h>
#include "lpipe/lpipe.hpp"
#include "lpipe/sync.hpp"
#include "lpipe_gen_all.hpp"

using namespace lpipe;

constexpr int kNumMessages = 1000000;
const char* kShmName = "/lpipe_benchmark";

int main() {
    SharedMemory::Unlink(kShmName);

    // Create pipe for results (child → parent)
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        std::cerr << "pipe failed\n";
        return 1;
    }
    // Create handshake pipe (parent → child)
    int handshake[2];
    if (pipe(handshake) != 0) {
        std::cerr << "handshake pipe failed\n";
        return 1;
    }

    // Initialize sender BEFORE fork so child inherits the mapping
    LpipeContext sender_ctx;
    if (!sender_ctx.InitializeSender(kShmName, lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces)) {
        std::cerr << "Sender init failed\n";
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        std::cerr << "fork failed\n";
        return 1;
    }

    if (pid == 0) {
        // Child = receiver
        close(pipefd[0]);    // close read end of result pipe
        close(handshake[1]); // close write end of handshake pipe

        // Wait for parent signal that sender is ready
        uint8_t ready = 0;
        ssize_t n = read(handshake[0], &ready, 1);
        if (n != 1 || ready != 1) {
            uint8_t err = 1;
            ssize_t wr2 = write(pipefd[1], &err, 1);
            (void)wr2;
            close(pipefd[1]);
            close(handshake[0]);
            _exit(1);
        }
        close(handshake[0]);

        // Use the inherited mapping — create new context to get fresh indices
        LpipeContext ctx;
        if (!ctx.InitializeReceiver(kShmName)) {
            uint8_t err = 2;
            ssize_t wr2 = write(pipefd[1], &err, 1);
            (void)wr2;
            close(pipefd[1]);
            _exit(1);
        }
        auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");

        uint64_t sum_latency = 0;
        uint64_t min_lat = UINT64_MAX;
        uint64_t max_lat = 0;
        int received = 0;
        uint8_t last_counter = 255;
        bool failed = false;

        while (received < kNumMessages) {
            lpipe_gen::VehicleState state;
            uint8_t counter = 0;
            uint64_t ts = 0;
            auto e = buf.Read(state, &counter, &ts);
            if (e == Error::Ok) {
                uint8_t expected = (last_counter + 1) & 0xFF;
                if (counter != expected) {
                    failed = true;
                    break;
                }
                uint64_t now = sync::NowNs();
                if (now >= ts) {
                    uint64_t lat = now - ts;
                    sum_latency += lat;
                    if (lat < min_lat) min_lat = lat;
                    if (lat > max_lat) max_lat = lat;
                }
                last_counter = counter;
                ++received;
            } else {
                failed = true;
                break;
            }
        }

        // Send results: [status(1), count(8), sum(8), min(8), max(8)]
        uint8_t status = failed ? 3 : 0;
        ssize_t wr = write(pipefd[1], &status, 1);
        if (wr != 1) _exit(1);

        uint64_t count = static_cast<uint64_t>(received);
        wr = write(pipefd[1], &count, sizeof(count));
        if (wr != static_cast<ssize_t>(sizeof(count))) _exit(1);

        wr = write(pipefd[1], &sum_latency, sizeof(sum_latency));
        if (wr != static_cast<ssize_t>(sizeof(sum_latency))) _exit(1);

        wr = write(pipefd[1], &min_lat, sizeof(min_lat));
        if (wr != static_cast<ssize_t>(sizeof(min_lat))) _exit(1);

        wr = write(pipefd[1], &max_lat, sizeof(max_lat));
        if (wr != static_cast<ssize_t>(sizeof(max_lat))) _exit(1);

        close(pipefd[1]);
        _exit(0);
    } else {
        // Parent = sender
        close(pipefd[1]);    // close write end of result pipe
        close(handshake[0]); // close read end of handshake pipe

        auto buf = sender_ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");

        // Signal child that sender is ready
        uint8_t ready = 1;
        ssize_t wr = write(handshake[1], &ready, 1);
        if (wr != 1) {
            std::cerr << "handshake write failed\n";
            return 1;
        }
        close(handshake[1]);

        uint64_t start_ns = sync::NowNs();
        for (int i = 0; i < kNumMessages; ++i) {
            lpipe_gen::VehicleState state{};
            state.speed_mps = static_cast<float>(i);
            state.gear = 1;
            state.rpm = 1000;
            state.flags = 0;
            // Retry with yield when buffer is full — the receiver will eventually drain
            Error e;
            int retries = 0;
            do {
                e = buf.TryWrite(state);
                if (e == Error::Busy) {
                    sched_yield();
                    ++retries;
                } else if (e != Error::Ok) {
                    std::cerr << "Write failed at " << i << " (error=" << static_cast<int>(e) << ")\n";
                    return 1;
                }
            } while (e != Error::Ok);
        }
        uint64_t send_done_ns = sync::NowNs();

        // Read results from pipe BEFORE waitpid to avoid deadlock
        uint8_t child_status = 255;
        ssize_t n = read(pipefd[0], &child_status, 1);
        if (n != 1) {
            std::cerr << "Failed to read child status\n";
            return 1;
        }

        uint64_t latency_count = 0;
        n = read(pipefd[0], &latency_count, sizeof(latency_count));
        if (n != static_cast<ssize_t>(sizeof(latency_count))) {
            std::cerr << "Failed to read latency count\n";
            return 1;
        }

        uint64_t sum_latency = 0;
        n = read(pipefd[0], &sum_latency, sizeof(sum_latency));
        if (n != static_cast<ssize_t>(sizeof(sum_latency))) {
            std::cerr << "Failed to read sum latency\n";
            return 1;
        }

        uint64_t min_lat = 0;
        n = read(pipefd[0], &min_lat, sizeof(min_lat));
        if (n != static_cast<ssize_t>(sizeof(min_lat))) {
            std::cerr << "Failed to read min latency\n";
            return 1;
        }

        uint64_t max_lat = 0;
        n = read(pipefd[0], &max_lat, sizeof(max_lat));
        if (n != static_cast<ssize_t>(sizeof(max_lat))) {
            std::cerr << "Failed to read max latency\n";
            return 1;
        }

        close(pipefd[0]);

        // Now wait for child to exit
        int wstatus = 0;
        waitpid(pid, &wstatus, 0);

        SharedMemory::Unlink(kShmName);

        if (child_status != 0) {
            std::cerr << "Receiver reported failure (status=" << static_cast<int>(child_status) << ")\n";
            return 1;
        }

        if (latency_count == 0) {
            std::cerr << "No latency samples collected\n";
            return 1;
        }

        uint64_t avg_lat = sum_latency / latency_count;
        double elapsed_sec = static_cast<double>(send_done_ns - start_ns) / 1e9;
        double throughput = static_cast<double>(kNumMessages) / elapsed_sec;

        std::cout << "=== lpipe Benchmark Results ===\n";
        std::cout << "Messages: " << kNumMessages << "\n";
        std::cout << "Latency (ns): min=" << min_lat << " avg=" << avg_lat << " max=" << max_lat << "\n";
        std::cout << "Sender throughput: " << std::fixed << std::setprecision(0) << throughput << " msgs/sec\n";
        std::cout << "Zero missed records: YES\n";
        return 0;
    }
}
