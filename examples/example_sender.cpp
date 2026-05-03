#include <iostream>
#include <unistd.h>
#include "lpipe/lpipe.hpp"
#include "lpipe_gen_all.hpp"

int main() {
    lpipe::LpipeContext ctx;
    if (!ctx.InitializeSender("/lpipe_example", lpipe_gen::kInterfaces, lpipe_gen::kNumInterfaces)) {
        std::cerr << "Failed to initialize sender\n";
        return 1;
    }
    auto buf = ctx.OpenTypedBuffer<lpipe_gen::VehicleState>("vehicle_state");
    lpipe_gen::VehicleState state{};
    for (int i = 0; i < 1000; ++i) {
        state.speed_mps = static_cast<float>(i) * 0.5f;
        state.gear = static_cast<uint8_t>((i % 6) + 1);
        state.rpm = 1000 + static_cast<uint32_t>(i * 10);
        state.flags = 0x01;
        auto e = buf.Write(state);
        if (e != lpipe::Error::Ok) {
            std::cerr << "Write error\n";
            return 1;
        }
        usleep(1000);
    }
    return 0;
}
