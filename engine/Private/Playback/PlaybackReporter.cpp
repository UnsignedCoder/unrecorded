#include "engine/Public/Playback/PlaybackReporter.h"

#include <cmath>
#include <format>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Stream/StreamResolver.h"

namespace unsignedhx {

namespace PlaybackPings {

Result<std::string> MakeCpn() {
    constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const Result<std::vector<std::uint8_t>> Random = AesGcm::RandomBytes(16);
    if (!Random) {
        return std::unexpected(Random.error());
    }
    std::string Cpn;
    for (const std::uint8_t Byte : *Random) {
        Cpn += Alphabet[Byte & 63]; // 64 symbols: masking keeps it uniform
    }
    return Cpn;
}

namespace {
    std::string Seconds(const double Value) {
        return std::format("{:.3f}", std::max(0.0, Value));
    }

    std::string WithParams(std::string Url, std::initializer_list<std::pair<const char*, std::string>> Params) {
        for (const auto& [Name, Value] : Params) {
            Url = StreamParsing::SetQueryParam(Url, Name, Value);
        }
        return Url;
    }
} // namespace

std::string BuildPlaybackPing(const std::string& BaseUrl, const std::string& Cpn) {
    return WithParams(BaseUrl, {{"ver", "2"}, {"cpn", Cpn}, {"cmt", "0.000"}, {"el", "detailpage"}});
}

std::string BuildWatchtimePing(const std::string& BaseUrl, const std::string& Cpn, const double StartSeconds, const double EndSeconds,
                               const double LengthSeconds, const bool bPlaying) {
    return WithParams(BaseUrl, {{"ver", "2"},
                                {"cpn", Cpn},
                                {"st", Seconds(StartSeconds)},
                                {"et", Seconds(EndSeconds)},
                                {"cmt", Seconds(EndSeconds)},
                                {"len", Seconds(LengthSeconds)},
                                {"state", bPlaying ? "playing" : "paused"},
                                {"el", "detailpage"}});
}

} // namespace PlaybackPings

PlaybackReporter::PlaybackReporter(SendFn InSend) : Send(std::move(InSend)) {
    Thread = std::jthread([this](std::stop_token Token) { Worker(Token); });
}

PlaybackReporter::~PlaybackReporter() {
    Thread.request_stop();
    Cv.notify_all();
}

void PlaybackReporter::Begin(const PlaybackTracking& Tracking, const std::chrono::seconds Length) {
    End();
    Result<std::string> NewCpn = PlaybackPings::MakeCpn();
    if (!NewCpn) {
        // Without a CSPRNG nonce this play is simply not reported (better than a guessable cpn).
        YTM_LOG(LogAudio, Error, "Play reporting skipped: {}", NewCpn.error().ToString());
        return;
    }
    std::string Ping;
    {
        std::scoped_lock Lock(Mutex);
        Current = Tracking;
        Cpn = std::move(*NewCpn);
        LengthSeconds = static_cast<double>(Length.count());
        bActive = true;
        bWasPlaying = false;
        SegmentStart = LastPosition = std::chrono::milliseconds{0};
        SegmentsSent = 0;
        if (!Current.PlaybackUrl.empty()) {
            Ping = PlaybackPings::BuildPlaybackPing(Current.PlaybackUrl, Cpn);
        }
    }
    if (!Ping.empty()) {
        Enqueue(std::move(Ping));
    }
}

void PlaybackReporter::Update(const std::chrono::milliseconds Position, const bool bPlaying) {
    std::scoped_lock Lock(Mutex);
    if (!bActive) {
        return;
    }
    using std::chrono::milliseconds;
    const bool bJumped = Position < LastPosition || Position - LastPosition > milliseconds{3000};
    if (bWasPlaying && !bJumped) {
        LastPosition = Position; // heard continuously up to here
    }
    if (bWasPlaying && (bJumped || !bPlaying)) {
        // Seek or pause: report what was heard; audio skipped by a seek is not watched.
        FlushSegmentLocked(/*bPlayingState*/ bPlaying);
    }
    if (!bWasPlaying || bJumped) {
        SegmentStart = Position;
    }
    LastPosition = Position;
    bWasPlaying = bPlaying;
    const milliseconds Interval = SegmentsSent == 0 ? milliseconds{10'000} : milliseconds{40'000};
    if (bPlaying && LastPosition - SegmentStart >= Interval) {
        FlushSegmentLocked(true);
        SegmentStart = LastPosition;
    }
}

void PlaybackReporter::End() {
    std::scoped_lock Lock(Mutex);
    if (!bActive) {
        return;
    }
    if (bWasPlaying) {
        FlushSegmentLocked(false);
    }
    bActive = false;
}

void PlaybackReporter::FlushSegmentLocked(const bool bPlayingState) {
    if (Current.WatchtimeUrl.empty() || LastPosition <= SegmentStart) {
        return;
    }
    const auto ToSeconds = [](std::chrono::milliseconds Ms) { return static_cast<double>(Ms.count()) / 1000.0; };
    Queue.push_back(PlaybackPings::BuildWatchtimePing(Current.WatchtimeUrl, Cpn, ToSeconds(SegmentStart), ToSeconds(LastPosition), LengthSeconds, bPlayingState));
    ++SegmentsSent;
    SegmentStart = LastPosition;
    Cv.notify_one();
}

void PlaybackReporter::Enqueue(std::string Url) {
    {
        std::scoped_lock Lock(Mutex);
        Queue.push_back(std::move(Url));
    }
    Cv.notify_one();
}

int PlaybackReporter::GetSentCount() const {
    std::scoped_lock Lock(Mutex);
    return Sent;
}

void PlaybackReporter::Flush() {
    std::unique_lock Lock(Mutex);
    DrainedCv.wait(Lock, [&] { return Queue.empty() && InFlight == 0; });
}

void PlaybackReporter::Worker(std::stop_token Token) {
    while (true) {
        std::string Url;
        {
            std::unique_lock Lock(Mutex);
            if (!Cv.wait(Lock, Token, [&] { return !Queue.empty(); })) {
                return;
            }
            Url = std::move(Queue.front());
            Queue.pop_front();
            ++InFlight;
        }
        const Result<void> Outcome = Send ? Send(Url) : Result<void>(MakeError(ErrorCode::InvalidState, "no sender"));
        if (!Outcome && Outcome.error().Code != ErrorCode::NotSignedIn) {
            YTM_LOG(LogAudio, Warning, "Playback stats ping failed: {}", Outcome.error().ToString());
        }
        {
            std::scoped_lock Lock(Mutex);
            --InFlight;
            if (Outcome) {
                ++Sent;
            }
        }
        DrainedCv.notify_all();
    }
}

} // namespace unsignedhx
