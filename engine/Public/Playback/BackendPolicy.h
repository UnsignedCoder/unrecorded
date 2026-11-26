#pragma once
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief Which backend plays. */
    enum class BackendChoice {
        /** Native engine (Premium, canary healthy). */
        Native,
        /** WebView2 fallback (YouTube's own player). */
        Fallback,
    };

    /** @brief What the startup decision is based on. */
    struct BackendInputs {
        /** A signed-in session is loaded. */
        bool bSignedIn = false;
        /** Premium status from AccountManager; nullopt if it could not be read. */
        std::optional<bool> bPremium;
        /** The startup canary's error, if it failed; nullopt if it passed. */
        std::optional<Error> CanaryError;
    };

    /** @brief The decision plus what to tell the user. */
    struct BackendDecision {
        /** Backend to use. */
        BackendChoice Choice = BackendChoice::Fallback;
        /** Why, for the log and the settings page. */
        std::string Reason;
        /** Show the non-blocking "playing through the fallback player" banner (unexpected fallback). */
        bool bShowBanner = false;
    };

    /**
     * @brief Startup backend choice (plan 3.7, 1.7.2, ADR-0017).
     *
     * - Signed out, or a free account: fallback, so YouTube's own player (and ads) apply. This
     *   is expected, so no banner.
     * - Premium (or Premium unknown) with a healthy canary: native.
     * - Canary failed: fallback with the banner, since native resolution is broken right now.
     */
    BackendDecision ChooseBackend(const BackendInputs& Inputs);

    /**
     * @brief Whether one track's native failure should be retried on the fallback
     *        (NeedsFallback, BotCheck, Forbidden, Unplayable from a format problem).
     * @note RegionRestricted, NotFound and NotSignedIn are not: YouTube's own player would fail too.
     */
    bool ShouldRetryOnFallback(const Error& NativeError);
} // namespace unsignedhx
