#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The Windows media overlay, lock screen and media keys through
     *        SystemMediaTransportControls (plan 9.1).
     *
     * A Win32 app gets its SMTC instance from `ISystemMediaTransportControlsInterop::GetForWindow`
     * for its top-level HWND. This class wraps that with C++/WinRT from the Windows SDK (no new
     * dependency, ADR-0047) and keeps WinRT types out of every other file (and out of Qt's way).
     *
     * - Metadata: title, artist, album (MediaPlaybackType::Music).
     * - Artwork: only from bytes we already hold (the engine's thumbnail cache, re-encoded as PNG
     *   by the caller), through an in-memory stream. Never a remote URL: Windows would fetch it
     *   itself, outside our host allowlist and our cache.
     * - Buttons: play, pause, next, previous; and seek requests from the timeline.
     * - Media keys arrive here too (Windows routes them to the active SMTC session), so nothing
     *   else in the app registers them.
     *
     * Button and seek callbacks run on a WinRT thread-pool thread: the caller posts them to its
     * own thread. All other methods must be called on the thread that created the session.
     * WinRT exceptions are caught inside and logged; they never escape.
     */
    class SmtcSession {
    public:
        /** Transport callbacks (any thread). */
        struct Callbacks {
            /** Play pressed (or the play media key). */
            std::function<void()> Play;
            /** Pause pressed. */
            std::function<void()> Pause;
            /** Next pressed. */
            std::function<void()> Next;
            /** Previous pressed. */
            std::function<void()> Previous;
            /** The user dragged the overlay's seek bar: target in ms. */
            std::function<void(std::int64_t)> Seek;
        };

        /** What to show (UTF-16, ready for WinRT). */
        struct Metadata {
            /** Track title. */
            std::wstring Title;
            /** Artists. */
            std::wstring Artist;
            /** Album. */
            std::wstring Album;
        };

        /**
         * @brief Gets the SMTC for a window and wires the buttons.
         * @param Hwnd The app's top-level window.
         * @param InCallbacks Button handlers.
         */
        static Result<std::unique_ptr<SmtcSession>> Create(void* Hwnd, Callbacks InCallbacks);
        ~SmtcSession();
        SmtcSession(const SmtcSession&) = delete;
        SmtcSession& operator=(const SmtcSession&) = delete;

        /** @brief Status, same values as Windows.Media.MediaPlaybackStatus (Closed 0 ... Paused 4). */
        void SetStatus(int Status);
        /** @brief Title, artist, album (clears the artwork; SetArtwork follows when its bytes arrive). */
        void SetMetadata(const Metadata& Info);
        /** @brief Artwork from encoded image bytes (PNG/JPEG); empty clears it. */
        void SetArtwork(const std::string& ImageBytes);
        /** @brief Seek bar: position and length in ms (length 0 hides the timeline). */
        void SetTimeline(std::int64_t PositionMs, std::int64_t DurationMs);
        /** @brief Enables or disables next/previous (end of the queue). */
        void SetNavigation(bool bCanNext, bool bCanPrevious);

    private:
        SmtcSession();
        /** The WinRT objects and event tokens (pimpl: no WinRT in this header). */
        struct State;
        /** Owned WinRT state. */
        std::unique_ptr<State> Impl;
    };
} // namespace unsignedhx
