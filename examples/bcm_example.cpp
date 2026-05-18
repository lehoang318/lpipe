#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_hvac_typed.hpp"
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
        lpipe_gen_hvac::Provider provider;

        int tick = 0;
        while (g_running) {
            // temperature: sinusoidal 18-28 degC
            lpipe_gen_hvac::temperature temp{};
            temp.value = 23.0f + 5.0f * std::sin(tick * 0.1f);
            provider.write_temperature(temp);

            // humidity: cosine 30-70%
            lpipe_gen_hvac::humidity hum{};
            hum.value = 50.0f + 20.0f * std::cos(tick * 0.1f);
            provider.write_humidity(hum);

            // air_quality: 0-500 AQI
            lpipe_gen_hvac::air_quality aq{};
            aq.value = static_cast<uint32_t>(100 + tick % 400);
            provider.write_air_quality(aq);

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            tick++;
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "BCM ERROR: %s\n", e.what());
        return 1;
    }
    return 0;
}
