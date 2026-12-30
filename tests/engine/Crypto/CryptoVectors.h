#pragma once
#include <string>
#include <vector>

// Known-answer vectors for Hash (SHA-1/256/512, HMAC-SHA256, HKDF-SHA256) and AesGcm, written
// without a test framework so the same checks run against every crypto backend (14.1.2,
// ADR-0257): the CNG build through gtest (CryptoVectorTests.cpp), and the OpenSSL libcrypto
// build through the standalone runner (CryptoVectorsMain.cpp, tools/android/check-crypto-posix.ps1)
// and, from 14.1.9, on the emulator.

namespace unsignedhx::Testing::CryptoVectors {
    /** @brief SHA-1, SHA-256 and SHA-512 against FIPS 180 examples (empty, "abc", 448-bit, 896-bit, a million 'a'). */
    std::vector<std::string> CheckHashes();

    /** @brief HMAC-SHA256 against RFC 4231 test cases 1 to 4, 6 and 7, plus an empty key and message. */
    std::vector<std::string> CheckHmac();

    /** @brief HKDF-SHA256 against RFC 5869 test cases 1 to 3, plus the length limits. */
    std::vector<std::string> CheckHkdf();

    /** @brief AES-256-GCM against the GCM specification's test cases 13 to 16, sealing and opening, and a flipped tag bit. */
    std::vector<std::string> CheckAesGcm();

    /** @brief Every check above; the returned strings describe the failures (empty means all passed). */
    std::vector<std::string> CheckAll();
} // namespace unsignedhx::Testing::CryptoVectors
