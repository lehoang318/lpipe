#include <iostream>
#include <unistd.h>
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

int main() {
    lpipe::LpipeContext ctx;
    if (!ctx.InitializeReceiver("/lpipe_example")) {
        std::cerr << "Failed to initialize receiver\n";
        return 1;
    }
    auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState state{};
    int count = 0;
    while (count < 1000) {
        auto e = buf.TryRead(state);
        if (e == lpipe::Error::Ok) {
            std::cout << "Received: speed=" << state.speed_mps
                      << " gear=" << (int)state.gear
                      << " rpm=" << state.rpm << "\n";
            ++count;
        } else if (e == lpipe::Error::Busy) {
            usleep(100);
        } else {
            std::cerr << "Read error\n";
            return 1;
        }
    }
    return 0;
}
