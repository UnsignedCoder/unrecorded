// Reads this process's media session back through the consumer-side API
// (GlobalSystemMediaTransportControlsSessionManager), the same view the Windows media flyout
// and the lock screen have. No Qt in this file (C++/WinRT and Qt headers kept apart).
#include "SmtcProbe.h"

#include <windows.h>

#include <chrono>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#pragma comment(lib, "windowsapp.lib")

namespace unsignedhx::tests {

bool ProbeOwnSmtcSession(SmtcProbeResult& Out) {
    bool bFound = false;
    // .get() blocks, which C++/WinRT forbids on an STA (the Qt GUI thread): use a worker in the MTA.
    std::thread Worker([&] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            namespace Control = winrt::Windows::Media::Control;
            wchar_t Path[MAX_PATH]{};
            GetModuleFileNameW(nullptr, Path, MAX_PATH);
            std::wstring Exe(Path);
            Exe = Exe.substr(Exe.find_last_of(L'\\') + 1);
            const auto Manager = Control::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
            for (const auto& Session : Manager.GetSessions()) {
                if (_wcsicmp(Session.SourceAppUserModelId().c_str(), Exe.c_str()) != 0) {
                    continue;
                }
                const auto Props = Session.TryGetMediaPropertiesAsync().get();
                Out.Title = Props.Title().c_str();
                Out.Artist = Props.Artist().c_str();
                Out.Album = Props.AlbumTitle().c_str();
                Out.bHasThumbnail = Props.Thumbnail() != nullptr;
                Out.Status = static_cast<int>(Session.GetPlaybackInfo().PlaybackStatus());
                const auto Timeline = Session.GetTimelineProperties();
                Out.PositionMs = std::chrono::duration_cast<std::chrono::milliseconds>(Timeline.Position()).count();
                Out.EndMs = std::chrono::duration_cast<std::chrono::milliseconds>(Timeline.EndTime()).count();
                bFound = true;
            }
            winrt::uninit_apartment();
        } catch (const winrt::hresult_error&) {
            bFound = false;
        }
    });
    Worker.join();
    return bFound;
}

} // namespace unsignedhx::tests
