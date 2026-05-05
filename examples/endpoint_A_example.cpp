/// \file
/// Example: Process A — sender of vehicle_state (itf0), receiver of diagnostics (itf1)
///
/// Run this in one terminal and endpoint_B_example in another.
/// Or run both with a short delay between them.

#include "lpipe_gen_all.hpp"
#include "lpipe/endpoint.hpp"
#include "lpipe/error.hpp"

#include <cstdio>
#include <chrono>
#include <thread>

int main() {
    fprintf(stderr, "=== Endpoint A (sender of vehicle_state, receiver of diagnostics) ===\n");

    // InterfaceConfig array: sender for itf0 (vehicle_state), receiver for itf1 (diagnostics)
    lpipe::InterfaceConfig configs[] = {
        {lpipe_gen::kInterfaceDef_vehicle_state, lpipe::Role::Sender},
        {lpipe_gen::kInterfaceDef_diagnostics,   lpipe::Role::Receiver},
    };

    const char* shm_name = "/lpipe_example";
    constexpr int N = 10;

    try {
        lpipe::Endpoint ep(configs, 2, shm_name);

        // Write N records on vehicle_state (itf0)
        fprintf(stderr, "Writing %d records on vehicle_state...\n", N);
        for (int i = 0; i < N; i++) {
            lpipe_gen::vehicle_state vs{};
            vs.speed_mps = 10.0f + static_cast<float>(i);
            vs.gear      = static_cast<uint8_t>((i % 6) + 1);
            vs.rpm       = 1000u + static_cast<uint32_t>(i * 500);
            vs.flags     = static_cast<uint8_t>(i & 0xFF);

            lpipe::Error err = ep.write(0, vs);
            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "  write(vehicle_state) #%d failed: %s\n",
                        i, lpipe::error_string(err));
                return 1;
            }
            fprintf(stderr, "  Wrote vehicle_state: speed=%.1f gear=%u rpm=%u flags=%u\n",
                    vs.speed_mps, vs.gear, vs.rpm, vs.flags);
        }

        // Read N records from diagnostics (itf1)
        fprintf(stderr, "Reading %d records from diagnostics...\n", N);
        int read = 0;
        while (read < N) {
            lpipe_gen::diagnostics diag{};
            uint8_t counter = 0;
            lpipe::Error err = ep.read(1, diag, nullptr, &counter);

            if (err == lpipe::Error::BufferEmpty) {
                // Wait for sender (Process B) to produce data
                std::this_thread::yield();
                continue;
            }

            if (err != lpipe::Error::Ok) {
                fprintf(stderr, "  read(diagnostics) #%d failed: %s\n",
                        read, lpipe::error_string(err));
                return 1;
            }

            fprintf(stderr, "  Read diagnostics: error_code=0x%X severity=%u message=\"%.16s\" counter=%u\n",
                    diag.error_code, diag.severity, diag.message, counter);
            read++;
        }

        fprintf(stderr, "Endpoint A completed successfully\n");

    } catch (const std::exception& e) {
        fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }

    return 0;
}
