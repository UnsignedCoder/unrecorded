#include <gtest/gtest.h>

#include <regex>

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/ContextBootstrap.h"
#include "engine/Public/InnerTube/InnerTubeClient.h"
#include "engine/Public/Net/HttpClient.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

// Phase 3.0 spike (signed out): what does /player offer today? Prints findings for
// docs/engine/STREAM_RESOLVER.md. Never asserts on YouTube's choices beyond "we got a
// response", because the point is to observe.
TEST(StreamSpike, LIVE_PlayerResponseShapeSignedOut) {
    HttpClient Http(DefaultUserAgent);
    ContextBootstrap Bootstrap(Http, Testing::TestTempDir("ytm-spike-context.json"), std::chrono::seconds(0));
    InnerTubeClient Client(Http, Bootstrap);
    auto Config = Client.GetConfig(true);
    ASSERT_TRUE(Config) << Config.error().ToString();
    std::printf("client %s %s, player %s\n", Config->ClientName.c_str(), Config->ClientVersion.c_str(), Config->PlayerId.c_str());

    // signatureTimestamp lives in base.js.
    auto Js = Http.Send(HttpRequest{.Url = "https://music.youtube.com" + Config->PlayerJsUrl, .MaxResponseBytes = 16 * 1024 * 1024});
    ASSERT_TRUE(Js) << Js.error().ToString();
    std::smatch M;
    const std::string Body = Js->Body;
    int Sts = 0;
    if (std::regex_search(Body, M, std::regex(R"((?:signatureTimestamp|sts)\s*:\s*(\d{5}))"))) {
        Sts = std::stoi(M[1]);
    }
    std::printf("base.js %zu bytes, signatureTimestamp=%d\n", Body.size(), Sts);

    for (const char* VideoId : {"dQw4w9WgXcQ", "kJQP7kiw5Fk"}) {
        nlohmann::json Request = {{"videoId", VideoId}, {"racyCheckOk", true}, {"contentCheckOk", true},
                                  {"playbackContext", {{"contentPlaybackContext", {{"signatureTimestamp", Sts}, {"html5Preference", "HTML5_PREF_WANTS"}}}}}};
        auto Player = Client.Post("player", Request);
        ASSERT_TRUE(Player) << Player.error().ToString();
        const auto& P = *Player;
        const std::string Status = P.value("/playabilityStatus/status"_json_pointer, std::string("?"));
        const std::string Reason = P.value("/playabilityStatus/reason"_json_pointer, std::string(""));
        std::printf("\n[%s] playability=%s %s\n", VideoId, Status.c_str(), Reason.c_str());
        const bool bSabr = P.contains("/streamingData/serverAbrStreamingUrl"_json_pointer);
        std::printf("  serverAbrStreamingUrl (SABR) present: %s\n", bSabr ? "yes" : "no");
        if (const auto F = P.find("streamingData"); F != P.end() && F->contains("adaptiveFormats")) {
            int Url = 0, Cipher = 0;
            for (const auto& Format : (*F)["adaptiveFormats"]) {
                const std::string Mime = Format.value("mimeType", "");
                if (Mime.rfind("audio/", 0) != 0) { continue; }
                const bool bUrl = Format.contains("url");
                Url += bUrl;
                Cipher += Format.contains("signatureCipher");
                std::printf("  itag %3d %-28s %7d bps  len=%s  %s\n", Format.value("itag", 0), Mime.substr(0, 28).c_str(), Format.value("bitrate", 0),
                            Format.value("contentLength", std::string("?")).c_str(), bUrl ? "url" : (Format.contains("signatureCipher") ? "cipher" : "NONE"));
            }
            std::printf("  audio formats: %d direct url, %d signatureCipher\n", Url, Cipher);
        } else {
            std::printf("  no adaptiveFormats in streamingData\n");
        }
        if (P.contains("/playerConfig/audioConfig/loudnessDb"_json_pointer)) {
            std::printf("  loudnessDb=%.2f\n", P["playerConfig"]["audioConfig"].value("loudnessDb", 0.0));
        }
    }
}
