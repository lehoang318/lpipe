#include "test_common.hpp"
#include "lpipe/shm.hpp"
#include <cstring>

using namespace lpipe;

TEST(create_open_unlink) {
    const char* name = "/lpipe_test_create";
    SharedMemory::Unlink(name); // cleanup from prior runs
    auto shm = SharedMemory::Create(name, 4096);
    ASSERT_TRUE(shm.has_value());
    ASSERT_EQ(shm->size(), 4096);
    ASSERT_NE(shm->data(), nullptr);
    // Write a valid GlobalHeader so that Open can read total_size via two-step mmap
    auto* gh = static_cast<GlobalHeader*>(shm->data());
    gh->magic = kMagic;
    gh->version = kVersion;
    gh->num_interfaces = 0;
    gh->total_size = 4096;
    gh->metadata_offset = AlignUp(sizeof(GlobalHeader), kCacheLineSize);
    gh->data_offset = gh->metadata_offset;
    // Fill remaining bytes after GlobalHeader with 0xAB
    std::memset(static_cast<uint8_t*>(shm->data()) + sizeof(GlobalHeader), 0xAB,
                4096 - sizeof(GlobalHeader));
    // Re-create should fail
    auto shm2 = SharedMemory::Create(name, 4096);
    ASSERT_TRUE(!shm2.has_value());
    // Close shm so Open can re-map
    shm.reset();
    // Open should succeed (reads total_size from GlobalHeader)
    auto shm3 = SharedMemory::Open(name);
    ASSERT_TRUE(shm3.has_value());
    ASSERT_EQ(shm3->size(), 4096);
    // Check that the 0xAB fill is visible at the metadata offset
    ASSERT_EQ(static_cast<uint8_t*>(shm3->data())[sizeof(GlobalHeader)], 0xAB);
    ASSERT_TRUE(SharedMemory::Unlink(name));
    // After unlink, Open should fail
    ASSERT_TRUE(!SharedMemory::Open(name).has_value());
}

TEST(manager_layout) {
    const char* name = "/lpipe_test_layout";
    SharedMemory::Unlink(name);
    InterfaceDef defs[] = {
        {"iface_a", 10, 24, 8},
        {"iface_b", 5,  8,  4},
    };
    ShmManager mgr;
    ASSERT_TRUE(mgr.Initialize(name, defs, 2));
    ASSERT_TRUE(mgr.TotalSize() > sizeof(GlobalHeader));
    auto* gh = mgr.GetGlobalHeader();
    ASSERT_EQ(gh->magic, kMagic);
    ASSERT_EQ(gh->version, kVersion);
    ASSERT_EQ(gh->num_interfaces, 2u);
    auto* meta = mgr.GetMetadataArray();
    ASSERT_TRUE(std::strcmp(meta[0].name, "iface_a") == 0);
    ASSERT_TRUE(std::strcmp(meta[1].name, "iface_b") == 0);
    ASSERT_EQ(meta[0].max_records, 10u);
    ASSERT_EQ(meta[1].max_records, 5u);
    ASSERT_EQ(meta[0].user_struct_offset_in_record, 16u);
    auto* found = mgr.FindInterface("iface_b");
    ASSERT_TRUE(found != nullptr);
    ASSERT_EQ(found->max_records, 5u);
    ASSERT_TRUE(SharedMemory::Unlink(name));
}

int main() {
    std::cout << "test_shm\n";
    RUN_TEST(create_open_unlink);
    RUN_TEST(manager_layout);
    std::cout << "All tests passed.\n";
    return 0;
}
