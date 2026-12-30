#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tests/engine/Crypto/CryptoVectors.h"

// The shared known-answer suite (CryptoVectors.cpp) against this build's crypto backend: CNG on
// Windows. The OpenSSL libcrypto backend runs the same functions through CryptoVectorsMain.cpp
// (tools/android/check-crypto-posix.ps1), and on the emulator with 14.1.9.

using namespace unsignedhx::Testing;

namespace {
    std::string Join(const std::vector<std::string>& Failures) {
        std::string Out;
        for (const std::string& Failure : Failures) {
            Out += Failure + "\n";
        }
        return Out;
    }
} // namespace

TEST(CryptoVectors, Sha1Sha256Sha512MatchFips180) {
    const std::vector<std::string> Failures = CryptoVectors::CheckHashes();
    EXPECT_TRUE(Failures.empty()) << Join(Failures);
}

TEST(CryptoVectors, HmacSha256MatchesRfc4231) {
    const std::vector<std::string> Failures = CryptoVectors::CheckHmac();
    EXPECT_TRUE(Failures.empty()) << Join(Failures);
}

TEST(CryptoVectors, HkdfSha256MatchesRfc5869) {
    const std::vector<std::string> Failures = CryptoVectors::CheckHkdf();
    EXPECT_TRUE(Failures.empty()) << Join(Failures);
}

TEST(CryptoVectors, AesGcm256MatchesTheGcmSpecification) {
    const std::vector<std::string> Failures = CryptoVectors::CheckAesGcm();
    EXPECT_TRUE(Failures.empty()) << Join(Failures);
}
