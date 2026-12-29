#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "engine/Public/Crypto/SecureMemory.h"

// The platform seam for wiping secrets and reading the OS CSPRNG (ADR-0251).

using namespace unsignedhx;

TEST(SecureMemory, ZeroClearsExactlyTheRange) {
    std::array<std::uint8_t, 8> Bytes{1, 2, 3, 4, 5, 6, 7, 8};
    SecureMemory::Zero(Bytes.data() + 2, 4);
    EXPECT_EQ(Bytes, (std::array<std::uint8_t, 8>{1, 2, 0, 0, 0, 0, 7, 8}));
    std::string Secret = "hunter2";
    SecureMemory::Zero(Secret.data(), Secret.size());
    EXPECT_EQ(Secret, std::string(7, '\0'));
    SecureMemory::Zero(nullptr, 0); // allowed, does nothing
    SecureMemory::Zero(Bytes.data(), 0);
}

TEST(SecureMemory, RandomFillsLargeAndEmptyBuffers) {
    EXPECT_TRUE(SecureMemory::Random({}));
    // Larger than one getrandom(2) call returns without blocking guarantees (256 bytes).
    std::vector<std::uint8_t> A(4096), B(4096);
    ASSERT_TRUE(SecureMemory::Random(A));
    ASSERT_TRUE(SecureMemory::Random(B));
    EXPECT_NE(A, B);
    // A 4 KiB CSPRNG output uses (nearly) every byte value; an unfilled tail would show as zeros.
    EXPECT_GT(std::set<std::uint8_t>(A.begin(), A.end()).size(), 200u);
    EXPECT_FALSE(std::all_of(A.end() - 64, A.end(), [](std::uint8_t V) { return V == 0; }));
}
