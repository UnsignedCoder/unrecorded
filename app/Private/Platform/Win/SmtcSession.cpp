// C++/WinRT from the Windows SDK. This file includes no Qt header (Qt's keyword macros and
// WinRT's projections are kept apart on purpose).
#include "app/Public/Platform/Win/SmtcSession.h"

#include <windows.h>
#include <shcore.h>
#include <shlwapi.h>
#include <systemmediatransportcontrolsinterop.h>

#include <algorithm>
#include <chrono>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>

#include "engine/Public/Core/LogCategories.h"

#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "shlwapi.lib")

namespace unsignedhx {

namespace Media = winrt::Windows::Media;
namespace Streams = winrt::Windows::Storage::Streams;

struct SmtcSession::State {
    /** The window's SMTC. */
    Media::SystemMediaTransportControls Controls{nullptr};
    /** Button handlers. */
    Callbacks Handlers;
    /** ButtonPressed subscription. */
    winrt::event_token ButtonToken{};
    /** PlaybackPositionChangeRequested subscription. */
    winrt::event_token SeekToken{};
};

namespace {
    /** Logs a WinRT failure (the HRESULT and message; nothing user-specific). */
    void LogWinRt(const char* Where, const winrt::hresult_error& Failure) {
        YTM_LOG(LogPlatform, Warning, "SMTC {}: 0x{:08X} {}", Where, static_cast<std::uint32_t>(Failure.code().value), winrt::to_string(Failure.message()));
    }
} // namespace

SmtcSession::SmtcSession() : Impl(std::make_unique<State>()) {}

SmtcSession::~SmtcSession() {
    if (!Impl->Controls) {
        return;
    }
    try {
        Impl->Controls.ButtonPressed(Impl->ButtonToken);
        Impl->Controls.PlaybackPositionChangeRequested(Impl->SeekToken);
        Impl->Controls.DisplayUpdater().ClearAll();
        Impl->Controls.PlaybackStatus(Media::MediaPlaybackStatus::Closed);
        Impl->Controls.IsEnabled(false);
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("teardown", Failure);
    }
}

Result<std::unique_ptr<SmtcSession>> SmtcSession::Create(void* Hwnd, Callbacks InCallbacks) {
    if (!Hwnd) {
        return MakeError(ErrorCode::InvalidArgument, "no window");
    }
    auto Session = std::unique_ptr<SmtcSession>(new SmtcSession());
    try {
        const auto Interop = winrt::get_activation_factory<Media::SystemMediaTransportControls, ISystemMediaTransportControlsInterop>();
        Media::SystemMediaTransportControls Controls{nullptr};
        winrt::check_hresult(Interop->GetForWindow(static_cast<HWND>(Hwnd), winrt::guid_of<Media::SystemMediaTransportControls>(), winrt::put_abi(Controls)));
        Controls.IsEnabled(true);
        Controls.IsPlayEnabled(true);
        Controls.IsPauseEnabled(true);
        Controls.IsNextEnabled(true);
        Controls.IsPreviousEnabled(true);
        Controls.IsStopEnabled(false);
        Controls.PlaybackStatus(Media::MediaPlaybackStatus::Closed);
        Controls.DisplayUpdater().Type(Media::MediaPlaybackType::Music);
        Session->Impl->Handlers = std::move(InCallbacks);
        // The handlers hold the State, not the session: the tokens are revoked before it goes.
        State* Shared = Session->Impl.get();
        Session->Impl->ButtonToken = Controls.ButtonPressed([Shared](const auto&, const Media::SystemMediaTransportControlsButtonPressedEventArgs& Args) {
            const Callbacks& H = Shared->Handlers;
            switch (Args.Button()) {
                case Media::SystemMediaTransportControlsButton::Play: if (H.Play) H.Play(); break;
                case Media::SystemMediaTransportControlsButton::Pause: if (H.Pause) H.Pause(); break;
                case Media::SystemMediaTransportControlsButton::Next: if (H.Next) H.Next(); break;
                case Media::SystemMediaTransportControlsButton::Previous: if (H.Previous) H.Previous(); break;
                default: break; // stop, record, fast-forward, rewind, channel up/down: not offered
            }
        });
        Session->Impl->SeekToken = Controls.PlaybackPositionChangeRequested([Shared](const auto&, const Media::PlaybackPositionChangeRequestedEventArgs& Args) {
            if (Shared->Handlers.Seek) {
                const auto Target = std::chrono::duration_cast<std::chrono::milliseconds>(Args.RequestedPlaybackPosition());
                Shared->Handlers.Seek(std::max<std::int64_t>(0, Target.count()));
            }
        });
        Session->Impl->Controls = Controls;
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("create", Failure);
        return MakeError(ErrorCode::Unknown, "SMTC isn't available");
    }
    return Session;
}

void SmtcSession::SetStatus(const int Status) {
    if (!Impl->Controls || Status < 0 || Status > 4) {
        return;
    }
    try {
        Impl->Controls.PlaybackStatus(static_cast<Media::MediaPlaybackStatus>(Status));
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("status", Failure);
    }
}

void SmtcSession::SetMetadata(const Metadata& Info) {
    if (!Impl->Controls) {
        return;
    }
    try {
        Media::SystemMediaTransportControlsDisplayUpdater Updater = Impl->Controls.DisplayUpdater();
        Updater.Type(Media::MediaPlaybackType::Music);
        Media::MusicDisplayProperties Music = Updater.MusicProperties();
        Music.Title(Info.Title);
        Music.Artist(Info.Artist);
        Music.AlbumTitle(Info.Album);
        Updater.Thumbnail(nullptr);
        Updater.Update();
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("metadata", Failure);
    }
}

void SmtcSession::SetArtwork(const std::string& ImageBytes) {
    if (!Impl->Controls) {
        return;
    }
    try {
        Media::SystemMediaTransportControlsDisplayUpdater Updater = Impl->Controls.DisplayUpdater();
        if (ImageBytes.empty()) {
            Updater.Thumbnail(nullptr);
            Updater.Update();
            return;
        }
        // A synchronous in-memory stream (SHCreateMemStream copies the bytes): no async .get() on the GUI STA.
        winrt::com_ptr<IStream> Memory;
        Memory.attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(ImageBytes.data()), static_cast<UINT>(ImageBytes.size())));
        if (!Memory) {
            return;
        }
        Streams::IRandomAccessStream Stream{nullptr};
        winrt::check_hresult(CreateRandomAccessStreamOverStream(Memory.get(), BSOS_DEFAULT, winrt::guid_of<Streams::IRandomAccessStream>(), winrt::put_abi(Stream)));
        Updater.Thumbnail(Streams::RandomAccessStreamReference::CreateFromStream(Stream));
        Updater.Update();
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("artwork", Failure);
    }
}

void SmtcSession::SetTimeline(const std::int64_t PositionMs, const std::int64_t DurationMs) {
    if (!Impl->Controls) {
        return;
    }
    try {
        Media::SystemMediaTransportControlsTimelineProperties Timeline;
        const std::chrono::milliseconds End{std::max<std::int64_t>(0, DurationMs)};
        const std::chrono::milliseconds Position{std::clamp<std::int64_t>(PositionMs, 0, std::max<std::int64_t>(0, DurationMs))};
        Timeline.StartTime(winrt::Windows::Foundation::TimeSpan{0});
        Timeline.MinSeekTime(winrt::Windows::Foundation::TimeSpan{0});
        Timeline.EndTime(End);
        Timeline.MaxSeekTime(End);
        Timeline.Position(Position);
        Impl->Controls.UpdateTimelineProperties(Timeline);
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("timeline", Failure);
    }
}

void SmtcSession::SetNavigation(const bool bCanNext, const bool bCanPrevious) {
    if (!Impl->Controls) {
        return;
    }
    try {
        Impl->Controls.IsNextEnabled(bCanNext);
        Impl->Controls.IsPreviousEnabled(bCanPrevious);
    } catch (const winrt::hresult_error& Failure) {
        LogWinRt("navigation", Failure);
    }
}

} // namespace unsignedhx
