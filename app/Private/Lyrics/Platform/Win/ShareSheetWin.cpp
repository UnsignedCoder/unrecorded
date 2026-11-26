// Windows share sheet (plan 8.6.2) through IDataTransferManagerInterop and C++/WinRT (Windows SDK
// headers, no extra dependency; ADR-0045). Kept free of Qt so <windows.h> and WinRT stay in this file.
#include "app/Public/Lyrics/ShareSheet.h"

#include <windows.h>
#include <shobjidl_core.h>

#include <memory>
#include <unordered_map>
#include <utility>

#include <winrt/base.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Storage.h>

namespace unsignedhx {

namespace {
    namespace WDT = winrt::Windows::ApplicationModel::DataTransfer;
    namespace WS = winrt::Windows::Storage;
    namespace WSS = winrt::Windows::Storage::Streams;
    namespace WF = winrt::Windows::Foundation;

    /**
     * One registration per window: the DataRequested handler stays subscribed and reads the
     * latest payload, so a second share replaces the first instead of stacking handlers.
     * GUI thread only (the share sheet and its events live on the window's thread).
     */
    struct WindowShare {
        /** The window's DataTransferManager. */
        WDT::DataTransferManager Manager{nullptr};
        /** Our DataRequested subscription. */
        winrt::event_token Token{};
        /** What the next request hands out (shared with in-flight async completions). */
        std::shared_ptr<const SharePayload> Payload;
    };

    /** Windows that have a handler (GUI thread only). */
    std::unordered_map<HWND, WindowShare>& Registrations() {
        static std::unordered_map<HWND, WindowShare> Map;
        return Map;
    }

    /** The payload's bytes as a WinRT array view. */
    winrt::array_view<const std::uint8_t> Bytes(const SharePayload& P) {
        return {P.Png.data(), static_cast<std::uint32_t>(P.Png.size())};
    }

    /** Fills a share request: text properties at once, then the bitmap and the streamed file (async, under a deferral). */
    void FillRequest(const WDT::DataRequest& Request, std::shared_ptr<const SharePayload> P) {
        WDT::DataPackage Data = Request.Data();
        Data.Properties().Title(winrt::hstring(P->Title));
        Data.Properties().Description(winrt::hstring(P->Description));
        WDT::DataRequestDeferral Deferral = Request.GetDeferral();

        WSS::InMemoryRandomAccessStream Stream;
        WSS::DataWriter Writer(Stream);
        Writer.WriteBytes(Bytes(*P));
        Writer.StoreAsync().Completed([Data, Deferral, Stream, Writer, P](const WF::IAsyncOperation<std::uint32_t>&, WF::AsyncStatus) {
            try {
                Writer.DetachStream();
                Stream.Seek(0);
                Data.SetBitmap(WSS::RandomAccessStreamReference::CreateFromStream(Stream));
                // A file too: many targets (mail, chat apps) only take storage items. Streamed from
                // memory, so nothing is written to disk.
                WS::StreamedFileDataRequestedHandler Provide([P](const WS::StreamedFileDataRequest& FileRequest) {
                    try {
                        WSS::DataWriter FileWriter(FileRequest);
                        FileWriter.WriteBytes(Bytes(*P));
                        FileWriter.StoreAsync().Completed([FileRequest, FileWriter](const WF::IAsyncOperation<std::uint32_t>&, WF::AsyncStatus) {
                            try {
                                FileWriter.DetachStream();
                                FileRequest.Close();
                            } catch (...) {
                            }
                        });
                    } catch (...) {
                        FileRequest.FailAndClose(WS::StreamedFileFailureMode::Failed);
                    }
                });
                WS::StorageFile::CreateStreamedFileAsync(winrt::hstring(P->FileName), Provide, nullptr)
                    .Completed([Data, Deferral](const WF::IAsyncOperation<WS::StorageFile>& Op, WF::AsyncStatus Status) {
                        try {
                            if (Status == WF::AsyncStatus::Completed) {
                                Data.SetStorageItems(winrt::single_threaded_vector<WS::IStorageItem>({Op.GetResults()}));
                            }
                        } catch (...) {
                        }
                        Deferral.Complete();
                    });
            } catch (...) {
                Deferral.Complete(); // the bitmap failed: the target gets the text only
            }
        });
    }
} // namespace

bool ShowShareSheet(const std::uintptr_t WindowHandle, SharePayload Payload, std::string& OutError) {
    const HWND Window = reinterpret_cast<HWND>(WindowHandle);
    if (!Window || !IsWindow(Window)) {
        OutError = "No window to share from";
        return false;
    }
    if (Payload.Png.empty() || Payload.Png.size() > 64u * 1024 * 1024) {
        OutError = "Nothing to share";
        return false;
    }
    try {
        auto Interop = winrt::get_activation_factory<WDT::DataTransferManager, IDataTransferManagerInterop>();
        WindowShare& Reg = Registrations()[Window];
        Reg.Payload = std::make_shared<const SharePayload>(std::move(Payload));
        if (!Reg.Manager) {
            WDT::DataTransferManager Manager{nullptr};
            winrt::check_hresult(Interop->GetForWindow(Window, winrt::guid_of<WDT::DataTransferManager>(), winrt::put_abi(Manager)));
            Reg.Token = Manager.DataRequested([Window](const WDT::DataTransferManager&, const WDT::DataRequestedEventArgs& Args) {
                try {
                    const auto It = Registrations().find(Window);
                    if (It == Registrations().end() || !It->second.Payload) {
                        return;
                    }
                    FillRequest(Args.Request(), It->second.Payload);
                } catch (...) {
                    // An exception must not cross into the WinRT event source.
                }
            });
            Reg.Manager = Manager;
        }
        winrt::check_hresult(Interop->ShowShareUIForWindow(Window));
        return true;
    } catch (const winrt::hresult_error& E) {
        OutError = "The share sheet didn't open (" + winrt::to_string(E.message()) + ")";
    } catch (...) {
        OutError = "The share sheet didn't open";
    }
    return false;
}

} // namespace unsignedhx
