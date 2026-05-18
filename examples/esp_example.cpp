#include "lpipe_gen_ego_all.hpp"
#include "lpipe_gen_ego_typed.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <cmath>
#include <csignal>
#include <thread>
#include <chrono>

static volatile sig_atomic_t g_running = 1;
static void signal_handler(int) { g_running = 0; }

int main() {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    try {
        lpipe_gen_ego::Provider provider;

        int tick = 0;
        while (g_running) {
            // wheel_speeds: 4 wheels with small variations
            lpipe_gen_ego::wheel_speeds ws{};
            float base = 15.0f + std::sin(tick * 0.05f) * 5.0f;
            ws.fl = base + 0.2f;
            ws.fr = base + 0.1f;
            ws.rl = base - 0.1f;
            ws.rr = base - 0.2f;
            provider.write_wheel_speeds(ws);

            // brake_states: alternating pattern
            lpipe_gen_ego::brake_states bs{};
            bs.fl = static_cast<uint8_t>((tick / 10) % 2);
            bs.fr = static_cast<uint8_t>((tick / 10 + 1) % 2);
            bs.rl = static_cast<uint8_t>((tick / 10) % 2);
            bs.rr = static_cast<uint8_t>((tick / 10 + 1) % 2);
            provider.write_brake_states(bs);

            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            tick++;
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "ESP ERROR: %s\n", e.what());
        return 1;
    }
    return 0;
}
