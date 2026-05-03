#include "test_common.hpp"
#include "lpipe/sync.hpp"
#include <thread>
#include <atomic>

using namespace lpipe;

TEST(spinlock_basic) {
    alignas(4) uint32_t lock = 0;
    ASSERT_TRUE(sync::TryLock(&lock));
    ASSERT_TRUE(!sync::TryLock(&lock));
    sync::Unlock(&lock);
    ASSERT_TRUE(sync::TryLock(&lock));
    sync::Unlock(&lock);
}

TEST(spinlock_threaded) {
    alignas(4) uint32_t lock = 0;
    std::atomic<uint32_t> counter{0};
    auto worker = [&]() {
        for (int i = 0; i < 10000; ++i) {
            while (!sync::TryLock(&lock)) {}
            uint32_t c = counter.load(std::memory_order_relaxed);
            counter.store(c + 1, std::memory_order_relaxed);
            sync::Unlock(&lock);
        }
    };
    std::thread t1(worker);
    std::thread t2(worker);
    t1.join();
    t2.join();
    ASSERT_EQ(counter.load(), 20000u);
}

TEST(record_state_machine) {
    alignas(4) uint32_t state = 0;
    ASSERT_TRUE(!sync::IsReady(&state));
    sync::MarkWriting(&state);
    ASSERT_TRUE(!sync::IsReady(&state));
    sync::MarkReady(&state);
    ASSERT_TRUE(sync::IsReady(&state));
    sync::MarkEmpty(&state);
    ASSERT_TRUE(!sync::IsReady(&state));
}

int main() {
    std::cout << "test_sync\n";
    RUN_TEST(spinlock_basic);
    RUN_TEST(spinlock_threaded);
    RUN_TEST(record_state_machine);
    std::cout << "All tests passed.\n";
    return 0;
}
