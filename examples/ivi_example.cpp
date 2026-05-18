#include "lpipe_gen_hvac_all.hpp"
#include "lpipe_gen_ego_all.hpp"
#include "lpipe_gen_hvac_typed.hpp"
#include "lpipe_gen_ego_typed.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <ctime>
#include <csignal>
#include <thread>
#include <chrono>

static volatile sig_atomic_t g_running = 1;
static void signal_handler(int) { g_running = 0; }

static void print_timestamp() {
    struct timespec ts;
    struct tm local;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &local);
    char buf[64];
    strftime(buf, sizeof(buf), "%b %d, %Y %H:%M:%S", &local);
    printf("%s", buf);
}

int main() {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    try {
        lpipe_gen_hvac::Consumer hvac;
        lpipe_gen_ego::Consumer ego;

        while (g_running) {
            bool had_data = false;

            // --- Read hvac attributes ---
            {
                lpipe_gen_hvac::temperature temp{};
                lpipe::Error err = hvac.read_temperature(temp);
                if (err == lpipe::Error::Ok) {
                    had_data = true;
                    printf("[bcm] ");
                    print_timestamp();
                    printf(": {temperature: %.1f}\n", temp.value);
                }
            }
            {
                lpipe_gen_hvac::humidity hum{};
                lpipe::Error err = hvac.read_humidity(hum);
                if (err == lpipe::Error::Ok) {
                    had_data = true;
                    printf("[bcm] ");
                    print_timestamp();
                    printf(": {humidity: %.1f}\n", hum.value);
                }
            }
            {
                lpipe_gen_hvac::air_quality aq{};
                lpipe::Error err = hvac.read_air_quality(aq);
                if (err == lpipe::Error::Ok) {
                    had_data = true;
                    printf("[bcm] ");
                    print_timestamp();
                    printf(": {air_quality: %u}\n", aq.value);
                }
            }

            // --- Read ego attributes ---
            {
                lpipe_gen_ego::wheel_speeds ws{};
                lpipe::Error err = ego.read_wheel_speeds(ws);
                if (err == lpipe::Error::Ok) {
                    had_data = true;
                    printf("[esp] ");
                    print_timestamp();
                    printf(": {wheel_speeds: fl=%.1f; fr=%.1f; rl=%.1f; rr=%.1f}\n",
                           ws.fl, ws.fr, ws.rl, ws.rr);
                }
            }
            {
                lpipe_gen_ego::brake_states bs{};
                lpipe::Error err = ego.read_brake_states(bs);
                if (err == lpipe::Error::Ok) {
                    had_data = true;
                    printf("[esp] ");
                    print_timestamp();
                    printf(": {brake_states: fl=%u; fr=%u; rl=%u; rr=%u}\n",
                           bs.fl, bs.fr, bs.rl, bs.rr);
                }
            }

            if (!had_data) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "IVI ERROR: %s\n", e.what());
        return 1;
    }
    return 0;
}
