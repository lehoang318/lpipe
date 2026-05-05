/// \file
/// Example: Process B — receiver of vehicle_state (itf0), sender of diagnostics (itf1)
///
/// Run this in another terminal while endpoint_A_example is running.

#include "lpipe_gen_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <cstring>
#include <chrono>
#include <thread>

int main() {
    fprintf(stderr, "=== Endpoint B (receiver of vehicle_state, sender of diagnostics) ===\n");

    // InterfaceConfig array: receiver for itf0 (vehicle_state), sender for itf1 (diagnostics)
    lpipe::InterfaceConfig configs[] = {
        {lpipe_gen::kInterfaceDef_vehicle_state, lpipe::Role::Receiver},
        {lpipe_gen::kInterfaceDef_diagnostics,   lpipe::Role::Sender},
    };

    const char* shm_name = "/lpipe_example";
    constexpr int N = 10;

    try {
        lpipe::Endpoint ep(configs, 2, shm_name);

        // Read N records from vehicle_state (itf0)
        fprintf(stderr, "Reading %d records from vehicle_state...\n", N);
        int read = 0;
        while (read < N) {
            lpipe_gen::vehicle_state vs{};
            uint8_t counter = 0;
            lpipe::Error err = ep.read(0, vs, nullptr, &counter);

            if (err == lpipe::Error::BufferEmpty) {
                // Wait for sender (Process A) to produce data
                std::this_thread::yield();
                continue;
            }

            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "  read(vehicle_state) #%d failed: %s\n",
                        read, lpipe::error_string(err));
                return 1;
            }

            fprintf(stderr, "  Read vehicle_state: speed=%.1f gear=%u rpm=%u flags=%u counter=%u\n",
                    vs.speed_mps, vs.gear, vs.rpm, vs.flags, counter);
            read++;
        }

        // Write N records on diagnostics (itf1)
        fprintf(stderr, "Writing %d records on diagnostics...\n", N);
        for (int i = 0; i < N; i++) {
            lpipe_gen::diagnostics diag{};
            diag.error_code = static_cast<uint32_t>(0x1000 + i);
            diag.severity   = static_cast<uint8_t>((i % 3) + 1);
            std::snprintf(reinterpret_cast<char*>(diag.message), sizeof(diag.message),
                          "diag msg #%d", i);

            lpipe::Error err = ep.write(1, diag);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "  write(diagnostics) #%d failed: %s\n",
                        i, lpipe::error_string(err));
                return 1;
            }
            fprintf(stderr, "  Wrote diagnostics: error_code=0x%X severity=%u message=\"%s\"\n",
                    diag.error_code, diag.severity, diag.message);
        }

        fprintf(stderr, "Endpoint B completed successfully\n");

    } catch (const std::exception& e) {
        fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }

    return 0;
}
