#pragma once
#include <gtest/gtest.h>

#include <cstdio>
#include <memory>
#include <string>

#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/InnerTube/MusicApi.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx::LiveTest {
    /**
     * @brief The signed-in stack a LIVE_ test talks to: the same objects ytm-cli wires, so every
     *        request goes through InnerTubeClient and its RateLimiter.
     *
     * Live tests run without YTM_DESKTOP_HOME (see tests/CMakeLists.txt), so Paths resolves to
     * the real profile and the session is the DPAPI-protected `cookies.bin` that `ytm-cli login`
     * saved. The cookies stay inside InnerTubeClient; nothing here prints or logs them.
     *
     * @note One test per process (ctest), run one after another: never in parallel.
     */
    struct Session {
        /** Shared HTTP client. */
        HttpClient Http{DefaultUserAgent};
        /** Context cache shared with the app and ytm-cli (saves a page fetch per test). */
        ContextBootstrap Bootstrap{Http, Paths::GetCacheDir() / "innertube_context.json"};
        /** Rate-limited, authenticated InnerTube client. */
        InnerTubeClient Client{Http, Bootstrap};
        /** Typed facade the tests exercise. */
        MusicApi Api{Client};
    };

    /**
     * @brief Opens the signed-in session, or returns null with a reason when there is none
     *        (the caller then skips).
     */
    inline std::unique_ptr<Session> Open(std::string& OutWhyNot) {
        if (const Result<void> Init = Paths::Initialise(); !Init) {
            OutWhyNot = Init.error().ToString();
            return nullptr;
        }
        Result<CookieJar> Jar = CredentialStore(Paths::GetDataDir() / "cookies.bin").Load();
        if (!Jar) {
            OutWhyNot = "no stored session (run ytm-cli login): " + Jar.error().ToString();
            return nullptr;
        }
        auto Out = std::make_unique<Session>();
        Out->Client.SetCookies(std::move(*Jar));
        return Out;
    }

    /**
     * @brief Prints how many requests a test sent (the suite total is summed from these lines)
     *        and fails the test if it went over its budget.
     */
    class RequestBudget {
    public:
        /**
         * @param InClient The client whose requests are counted.
         * @param InLimit Most requests this test may send.
         */
        RequestBudget(const InnerTubeClient& InClient, std::uint64_t InLimit) : Client(InClient), Limit(InLimit) {}
        ~RequestBudget() {
            const std::uint64_t Sent = Client.GetRequestCount();
            std::printf("[live] %s: %llu request(s)\n", ::testing::UnitTest::GetInstance()->current_test_info()->name(), static_cast<unsigned long long>(Sent));
            EXPECT_LE(Sent, Limit) << "request budget";
        }
        RequestBudget(const RequestBudget&) = delete;
        RequestBudget& operator=(const RequestBudget&) = delete;

    private:
        /** Counted client. */
        const InnerTubeClient& Client;
        /** Budget. */
        std::uint64_t Limit;
    };
} // namespace unsignedhx::LiveTest

/** Opens the live session into `Live` or skips the test. */
#define YTM_OPEN_LIVE_SESSION(Live)                                                  \
    std::string LiveWhyNot##Live;                                                    \
    auto Live = ::unsignedhx::LiveTest::Open(LiveWhyNot##Live);                      \
    if (!Live) {                                                                     \
        GTEST_SKIP() << LiveWhyNot##Live;                                            \
    }
