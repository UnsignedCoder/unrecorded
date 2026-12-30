#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "tests/engine/Crypto/CryptoVectors.h"

// Standalone runner for the shared known-answer suite against the POSIX crypto backend (OpenSSL
// libcrypto, 14.1.2): no test framework, so it builds wherever the engine's POSIX crypto files
// do. tools/android/check-crypto-posix.ps1 builds and runs it in a Linux container against the
// same OpenSSL 3.5.10 tarball Android uses; the NDK compile check (check-posix.cmake) compiles it
// for Android. Exit code 0 means every vector matched.
//
// It also cross-checks our portable HKDF (Private/Crypto/Hash.cpp over the platform HMAC)
// against OpenSSL's own EVP_KDF "HKDF" on random inputs, so the one HKDF both platforms share is
// held against an independent implementation, not only against the three RFC vectors.

namespace {
    /** OpenSSL's HKDF-SHA256 (extract and expand), or an empty vector on failure. */
    std::vector<std::uint8_t> OpensslHkdf(const std::vector<std::uint8_t>& Ikm, const std::vector<std::uint8_t>& Salt, const std::string& Info,
                                          const std::size_t Length) {
        EVP_KDF* Kdf = EVP_KDF_fetch(nullptr, OSSL_KDF_NAME_HKDF, nullptr);
        if (Kdf == nullptr) {
            return {};
        }
        EVP_KDF_CTX* Ctx = EVP_KDF_CTX_new(Kdf);
        EVP_KDF_free(Kdf);
        if (Ctx == nullptr) {
            return {};
        }
        std::vector<std::uint8_t> IkmCopy = Ikm, SaltCopy = Salt;
        std::string InfoCopy = Info;
        char Digest[] = "SHA256";
        std::vector<OSSL_PARAM> Params;
        Params.push_back(OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, Digest, 0));
        Params.push_back(OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, IkmCopy.data(), IkmCopy.size()));
        if (!SaltCopy.empty()) {
            Params.push_back(OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, SaltCopy.data(), SaltCopy.size()));
        }
        if (!InfoCopy.empty()) {
            Params.push_back(OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, InfoCopy.data(), InfoCopy.size()));
        }
        Params.push_back(OSSL_PARAM_construct_end());
        std::vector<std::uint8_t> Out(Length);
        const int Ok = EVP_KDF_derive(Ctx, Out.data(), Out.size(), Params.data());
        EVP_KDF_CTX_free(Ctx);
        return Ok == 1 ? Out : std::vector<std::uint8_t>{};
    }

    std::vector<std::uint8_t> RandomBytes(const std::size_t Count) {
        std::vector<std::uint8_t> Out(Count);
        if (!unsignedhx::SecureMemory::Random(Out)) {
            Out.clear();
        }
        return Out;
    }

    /** Our HkdfSha256 against OpenSSL's on 200 random (IKM, salt, info, length) sets. */
    std::vector<std::string> CrossCheckHkdf() {
        std::vector<std::string> Failures;
        for (int Round = 0; Round < 200; ++Round) {
            const std::vector<std::uint8_t> Sizes = RandomBytes(4);
            if (Sizes.size() != 4) {
                Failures.push_back("getrandom failed");
                return Failures;
            }
            const std::vector<std::uint8_t> Ikm = RandomBytes(1 + Sizes[0] % 100);
            const std::vector<std::uint8_t> Salt = RandomBytes(Sizes[1] % 3 == 0 ? 0 : Sizes[1] % 80);
            const std::vector<std::uint8_t> InfoBytes = RandomBytes(Sizes[2] % 60);
            const std::string Info(InfoBytes.begin(), InfoBytes.end());
            const std::size_t Length = 1 + (static_cast<std::size_t>(Sizes[3]) * 31) % (255 * 32);
            const auto Ours = unsignedhx::Hash::HkdfSha256(Ikm, Salt, Info, Length);
            const std::vector<std::uint8_t> Theirs = OpensslHkdf(Ikm, Salt, Info, Length);
            if (!Ours || Theirs.empty() || *Ours != Theirs) {
                Failures.push_back("HKDF cross-check round " + std::to_string(Round) + " (length " + std::to_string(Length) + ") differs from EVP_KDF");
            }
        }
        return Failures;
    }
} // namespace

int main() {
    std::vector<std::string> Failures = unsignedhx::Testing::CryptoVectors::CheckAll();
    const std::vector<std::string> Cross = CrossCheckHkdf();
    Failures.insert(Failures.end(), Cross.begin(), Cross.end());
    for (const std::string& Failure : Failures) {
        std::fprintf(stderr, "FAIL %s\n", Failure.c_str());
    }
    std::printf("crypto vectors on %s: %zu failures (SHA-1/256/512, HMAC RFC 4231, HKDF RFC 5869 + 200 EVP_KDF cross-checks, AES-256-GCM)\n",
                OpenSSL_version(OPENSSL_VERSION), Failures.size());
    return Failures.empty() ? 0 : 1;
}
