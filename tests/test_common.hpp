#pragma once
#include <iostream>
#include <cstdlib>

#define TEST(name) void test_##name()
#define RUN_TEST(name) do { std::cout << "  test_" #name " ... "; test_##name(); std::cout << "PASS\n"; } while(0)
#define ASSERT_TRUE(x) do { if (!(x)) { std::cerr << "FAIL: " #x " at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
#define ASSERT_EQ(a,b) do { if ((a) != (b)) { std::cerr << "FAIL: " #a " (" << (a) << ") != " #b " (" << (b) << ") at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
#define ASSERT_NE(a,b) do { if ((a) == (b)) { std::cerr << "FAIL: " #a " == " #b " at " << __FILE__ ":" << __LINE__ << "\n"; std::exit(1); } } while(0)
