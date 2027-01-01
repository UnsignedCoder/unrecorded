#include "engine/Public/Auth/PlatformLogin.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>

#include "engine/Public/Core/LogCategories.h"

// The sign-in broker between the engine and a platform sign-in screen (ADR-0347). Portable, so the
// desktop test suite covers it; only Android registers a launcher (app/android/native/WebJni.cpp).

namespace unsignedhx {

namespace {
    constexpr std::size_t MaxHeaderBytes = 16 * 1024;
    constexpr std::size_t MaxHeaderPairs = 200;

    bool IsControl(const char C) {
        const auto Byte = static_cast<unsigned char>(C);
        return Byte < 0x20 || Byte == 0x7F;
    }

    std::string_view Trim(std::string_view Text) {
        while (!Text.empty() && Text.front() == ' ') {
            Text.remove_prefix(1);
        }
        while (!Text.empty() && Text.back() == ' ') {
            Text.remove_suffix(1);
        }
        return Text;
    }

    const char* ModeName(const PlatformLoginMode Mode) {
        switch (Mode) {
            case PlatformLoginMode::WebView: return "webview";
            case PlatformLoginMode::AddAccount: return "add-account";
            case PlatformLoginMode::CookiesFile: return "cookies-file";
        }
        return "?";
    }
} // namespace

struct PlatformLogin::State {
    mutable std::mutex Mutex;
    std::condition_variable_any Changed;
    Launcher Launch;
    ProfileWiper Wipe;
    Closer Close;
    bool bCookiesFileNext = false;
    /** A Run is waiting (only one at a time). */
    bool bWaiting = false;
    PlatformLoginMode WaitingMode = PlatformLoginMode::WebView;
    /** The delivered session, or the reason the wait ended. */
    std::optional<CookieJar> Delivered;
    bool bCancelled = false;
};

PlatformLogin::PlatformLogin() : S(std::make_unique<State>()) {}
PlatformLogin::~PlatformLogin() = default;

PlatformLogin& PlatformLogin::Get() {
    static PlatformLogin Instance;
    return Instance;
}

void PlatformLogin::SetLauncher(Launcher InLauncher) {
    std::scoped_lock Lock(S->Mutex);
    S->Launch = std::move(InLauncher);
}

void PlatformLogin::SetProfileWiper(ProfileWiper InWiper) {
    std::scoped_lock Lock(S->Mutex);
    S->Wipe = std::move(InWiper);
}

void PlatformLogin::SetCloser(Closer InCloser) {
    std::scoped_lock Lock(S->Mutex);
    S->Close = std::move(InCloser);
}

void PlatformLogin::RequestCookiesFileNext() {
    std::scoped_lock Lock(S->Mutex);
    S->bCookiesFileNext = true;
}

bool PlatformLogin::IsWaiting() const {
    std::scoped_lock Lock(S->Mutex);
    return S->bWaiting;
}

PlatformLoginMode PlatformLogin::GetWaitingMode() const {
    std::scoped_lock Lock(S->Mutex);
    return S->bWaiting ? S->WaitingMode : PlatformLoginMode::WebView;
}

Result<CookieJar> PlatformLogin::Run(const bool bAddAccount, const std::stop_token Stop, const std::chrono::milliseconds Timeout) {
    Launcher Launch;
    PlatformLoginMode Mode = bAddAccount ? PlatformLoginMode::AddAccount : PlatformLoginMode::WebView;
    {
        std::scoped_lock Lock(S->Mutex);
        if (!S->Launch) {
            return MakeError(ErrorCode::InvalidState, "no sign-in screen is available in this process");
        }
        if (S->bWaiting) {
            return MakeError(ErrorCode::InvalidState, "a sign-in is already open");
        }
        if (S->bCookiesFileNext) {
            Mode = PlatformLoginMode::CookiesFile;
        }
        S->bCookiesFileNext = false;
        S->bWaiting = true;
        S->WaitingMode = Mode;
        S->Delivered.reset();
        S->bCancelled = false;
        Launch = S->Launch;
    }
    YTM_LOG(LogAuth, Info, "Platform sign-in opened ({})", ModeName(Mode));
    // The launcher only starts an activity; it never blocks on the user, so it runs unlocked.
    if (!Launch(Mode)) {
        std::scoped_lock Lock(S->Mutex);
        S->bWaiting = false;
        return MakeError(ErrorCode::Unknown, "the sign-in screen could not be opened");
    }
    std::unique_lock Lock(S->Mutex);
    (void)S->Changed.wait_for(Lock, Stop, Timeout, [this] { return S->Delivered.has_value() || S->bCancelled; });
    S->bWaiting = false;
    const bool bUserCancelled = S->bCancelled;
    std::optional<CookieJar> Jar = std::move(S->Delivered);
    S->Delivered.reset();
    Closer Close = S->Close;
    Lock.unlock();
    if (Jar && !Stop.stop_requested()) {
        YTM_LOG(LogAuth, Info, "Platform sign-in delivered a session ({} cookies)", Jar->Size()); // names and values never
        return std::move(*Jar);
    }
    if (!Jar && !bUserCancelled && Close) {
        Close(); // the engine stopped waiting (sign-out, timeout) while the screen is still open
    }
    if (Jar || bUserCancelled || Stop.stop_requested()) {
        YTM_LOG(LogAuth, Info, "Platform sign-in cancelled");
        return MakeError(ErrorCode::Cancelled, Jar ? "sign-out requested while signing in" : "sign-in cancelled");
    }
    YTM_LOG(LogAuth, Warning, "Platform sign-in timed out");
    return MakeError(ErrorCode::Timeout, "sign-in timed out");
}

CookieJar PlatformLogin::ParseCookieHeader(std::string_view Header) {
    CookieJar Jar;
    if (Header.size() > MaxHeaderBytes) {
        Header = Header.substr(0, MaxHeaderBytes);
    }
    std::size_t Pairs = 0;
    while (!Header.empty() && Pairs < MaxHeaderPairs) {
        const std::size_t End = Header.find(';');
        const std::string_view Pair = Header.substr(0, End);
        Header = End == std::string_view::npos ? std::string_view{} : Header.substr(End + 1);
        ++Pairs;
        const std::size_t Eq = Pair.find('=');
        if (Eq == std::string_view::npos) {
            continue;
        }
        const std::string_view Name = Trim(Pair.substr(0, Eq));
        const std::string_view Value = Trim(Pair.substr(Eq + 1));
        const bool bBadName = Name.empty() || std::ranges::any_of(Name, [](const char C) { return IsControl(C) || C == '=' || C == ' '; });
        if (bBadName || std::ranges::any_of(Value, IsControl)) {
            continue;
        }
        Jar.Set(std::string(Name), std::string(Value));
    }
    return Jar;
}

Result<void> PlatformLogin::DeliverCookieHeader(const std::string_view Header) {
    {
        std::scoped_lock Lock(S->Mutex);
        if (!S->bWaiting || S->Delivered || S->bCancelled) {
            return MakeError(ErrorCode::InvalidState, "no sign-in is waiting");
        }
    }
    CookieJar Jar = ParseCookieHeader(Header);
    if (!Jar.HasSignedInSession()) {
        return MakeError(ErrorCode::NotSignedIn, "no signed-in YouTube session yet");
    }
    std::scoped_lock Lock(S->Mutex);
    if (!S->bWaiting || S->Delivered || S->bCancelled) {
        return MakeError(ErrorCode::InvalidState, "no sign-in is waiting");
    }
    S->Delivered = std::move(Jar);
    S->Changed.notify_all();
    return {};
}

Result<void> PlatformLogin::DeliverCookiesFile(const std::string_view Content, const std::int64_t NowUnixSeconds) {
    {
        std::scoped_lock Lock(S->Mutex);
        if (!S->bWaiting || S->Delivered || S->bCancelled) {
            return MakeError(ErrorCode::InvalidState, "no sign-in is waiting");
        }
    }
    if (Content.size() > MaxCookiesFileBytes) {
        return MakeError(ErrorCode::ParseError, "the file is too large to be a cookies.txt");
    }
    Result<CookieJar> Jar = CookieJar::ParseNetscapeFile(Content, NowUnixSeconds);
    if (!Jar) {
        return std::unexpected(Jar.error());
    }
    if (!Jar->HasSignedInSession()) {
        return MakeError(ErrorCode::NotSignedIn, "the file has YouTube cookies but no signed-in session");
    }
    std::scoped_lock Lock(S->Mutex);
    if (!S->bWaiting || S->Delivered || S->bCancelled) {
        return MakeError(ErrorCode::InvalidState, "no sign-in is waiting");
    }
    S->Delivered = std::move(*Jar);
    S->Changed.notify_all();
    return {};
}

void PlatformLogin::Cancel() {
    std::scoped_lock Lock(S->Mutex);
    if (S->bWaiting && !S->Delivered) {
        S->bCancelled = true;
        S->Changed.notify_all();
    }
}

Result<void> PlatformLogin::WipeProfile() {
    ProfileWiper Wipe;
    {
        std::scoped_lock Lock(S->Mutex);
        Wipe = S->Wipe;
    }
    if (!Wipe) {
        return {}; // no WebView in this process, so no profile to wipe
    }
    if (!Wipe()) {
        YTM_LOG(LogAuth, Warning, "The sign-in WebView profile could not be wiped");
        return MakeError(ErrorCode::IoError, "the sign-in browser data could not be deleted");
    }
    YTM_LOG(LogAuth, Info, "Sign-in WebView profile wiped");
    return {};
}

} // namespace unsignedhx
