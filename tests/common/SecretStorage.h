#pragma once
#include <cstdint>
#include <span>

#include <gtest/gtest.h>

#include "engine/Public/Crypto/SecretProtector.h"

namespace unsignedhx::Testing {
    /**
     * @brief True when SecretProtector can seal a secret on this platform: DPAPI on Windows; on
     *        Android false until the Keystore host lands (ROADMAP 14.2.2), because the POSIX
     *        SecretProtector is a stub that fails closed.
     *
     * Asked once per process with a throwaway one-byte secret (no TPM, so nothing is created).
     */
    inline bool SecretStorageAvailable() {
        static const bool bAvailable = [] {
            const std::uint8_t Probe = 1;
            SecretProtectorOptions Options;
            Options.bUseTpm = false;
            return SecretProtector("unsignedhx.ytm-tests.probe", Options).Protect(std::span(&Probe, 1), "probe").has_value();
        }();
        return bAvailable;
    }
} // namespace unsignedhx::Testing

/**
 * Skips the current test when secrets can't be sealed here (see SecretStorageAvailable). Use it in
 * tests whose subject stores a secret (CredentialStore, JamIdentity's key file, the audio cache
 * key, ConnectGroupStore, ApiKeyStore): on Android they run again once the Keystore host exists.
 */
#define YTM_SKIP_WITHOUT_SECRET_STORAGE()                                                                                                  \
    do {                                                                                                                                   \
        if (!::unsignedhx::Testing::SecretStorageAvailable()) {                                                                            \
            GTEST_SKIP() << "SecretProtector is a fail-closed stub on this platform until the Android Keystore host (ROADMAP 14.2.2)";   \
        }                                                                                                                                  \
    } while (false)
