#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace unsignedhx {
    /** @brief What the Windows share sheet offers to the target app (8.6.2). Only these fields: no paths, no ids. */
    struct SharePayload {
        /** The card as PNG bytes (offered as a bitmap and as a streamed, in-memory .png file). */
        std::vector<std::uint8_t> Png;
        /** Share sheet title (the track title). */
        std::wstring Title;
        /** Share sheet description (the artist). */
        std::wstring Description;
        /** Display name of the streamed file, e.g. "Song lyrics.png" (already sanitised). */
        std::wstring FileName;
    };

    /**
     * @brief Opens the Windows share sheet for a window with an image (IDataTransferManagerInterop).
     *
     * Nothing is written to disk: the bitmap comes from an in-memory stream and the file is a
     * streamed StorageFile whose bytes come from Payload. Must be called on the window's thread
     * (the GUI thread); returns at once (the sheet is asynchronous).
     *
     * @param WindowHandle The top-level window (HWND as an integer; QWindow::winId()).
     * @param Payload The image and its text.
     * @param OutError Set to a short reason on failure.
     * @return True if the sheet was asked to open.
     * @note Platform code: app/Private/Lyrics/Platform/Win (Windows) or a stub that returns false.
     */
    bool ShowShareSheet(std::uintptr_t WindowHandle, SharePayload Payload, std::string& OutError);
} // namespace unsignedhx
