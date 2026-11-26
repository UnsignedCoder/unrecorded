#include "app/Public/Platform/Win/TaskbarButton.h"

#include <algorithm>

#include <windows.h>
#include <shobjidl.h>

#include "engine/Public/Core/LogCategories.h"

#pragma comment(lib, "ole32.lib")

namespace unsignedhx {

namespace {
    ITaskbarList3* AsTaskbar(void* Pointer) { return static_cast<ITaskbarList3*>(Pointer); }

    /** Toolbar command ids (WM_COMMAND LOWORD). */
    constexpr UINT FirstButtonId = 0x5100;
} // namespace

TaskbarButton::TaskbarButton(void* InHwnd, Icons InIcons) : Hwnd(InHwnd), ButtonIcons(InIcons) {
    ButtonCreatedMessage = RegisterWindowMessageW(L"TaskbarButtonCreated");
    // A plain (non-elevated) process receives it anyway; this only matters if we ever run elevated.
    ChangeWindowMessageFilterEx(static_cast<HWND>(Hwnd), ButtonCreatedMessage, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(static_cast<HWND>(Hwnd), WM_COMMAND, MSGFLT_ALLOW, nullptr);
    // The button may already exist (the window was shown before we were created).
    Initialise();
}

TaskbarButton::~TaskbarButton() {
    if (Taskbar) {
        AsTaskbar(Taskbar)->SetProgressState(static_cast<HWND>(Hwnd), TBPF_NOPROGRESS);
        AsTaskbar(Taskbar)->Release();
    }
}

void TaskbarButton::Initialise() {
    if (Taskbar) {
        AsTaskbar(Taskbar)->Release();
        Taskbar = nullptr;
    }
    const bool bHadButtons = bButtonsAdded;
    ITaskbarList3* List = nullptr;
    if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&List))) || FAILED(List->HrInit())) {
        if (List) {
            List->Release();
        }
        YTM_LOG(LogPlatform, Warning, "ITaskbarList3 isn't available");
        return;
    }
    Taskbar = List;
    THUMBBUTTON Buttons[3]{};
    for (UINT I = 0; I < 3; ++I) {
        Buttons[I].dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        Buttons[I].iId = FirstButtonId + I;
        Buttons[I].dwFlags = THBF_DISABLED;
    }
    Buttons[0].hIcon = static_cast<HICON>(ButtonIcons.Previous);
    Buttons[1].hIcon = static_cast<HICON>(ButtonIcons.Play);
    Buttons[2].hIcon = static_cast<HICON>(ButtonIcons.Next);
    wcscpy_s(Buttons[0].szTip, L"Previous");
    wcscpy_s(Buttons[1].szTip, L"Play");
    wcscpy_s(Buttons[2].szTip, L"Next");
    // Fails with E_FAIL before the button exists; TaskbarButtonCreated brings us back here.
    // A second add for the same button fails too: then the earlier buttons are still there.
    bButtonsAdded = SUCCEEDED(List->ThumbBarAddButtons(static_cast<HWND>(Hwnd), 3, Buttons)) || bHadButtons;
    if (bButtonsAdded) {
        UpdateButtons();
        const ProgressState State = LastState;
        LastState = ProgressState::None;
        SetProgress(State, LastCompleted, LastTotal);
    }
}

void TaskbarButton::UpdateButtons() {
    if (!Taskbar || !bButtonsAdded) {
        return;
    }
    THUMBBUTTON Buttons[3]{};
    for (UINT I = 0; I < 3; ++I) {
        Buttons[I].dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        Buttons[I].iId = FirstButtonId + I;
        Buttons[I].dwFlags = bHasTrack ? THBF_ENABLED : THBF_DISABLED;
    }
    Buttons[0].hIcon = static_cast<HICON>(ButtonIcons.Previous);
    Buttons[1].hIcon = static_cast<HICON>(bPlaying ? ButtonIcons.Pause : ButtonIcons.Play);
    Buttons[2].hIcon = static_cast<HICON>(ButtonIcons.Next);
    wcscpy_s(Buttons[0].szTip, L"Previous");
    wcscpy_s(Buttons[1].szTip, bPlaying ? L"Pause" : L"Play");
    wcscpy_s(Buttons[2].szTip, L"Next");
    AsTaskbar(Taskbar)->ThumbBarUpdateButtons(static_cast<HWND>(Hwnd), 3, Buttons);
}

std::optional<TaskbarButton::Button> TaskbarButton::HandleMessage(void* MessageHwnd, const std::uint32_t Message, const std::uintptr_t WParam) {
    if (MessageHwnd != Hwnd) {
        return std::nullopt;
    }
    if (ButtonCreatedMessage != 0 && Message == ButtonCreatedMessage) {
        Initialise(); // new taskbar (first show, or Explorer restarted)
        return std::nullopt;
    }
    if (Message == WM_COMMAND && HIWORD(WParam) == THBN_CLICKED) {
        const UINT Id = LOWORD(WParam);
        if (Id >= FirstButtonId && Id < FirstButtonId + 3) {
            return static_cast<Button>(Id - FirstButtonId);
        }
    }
    return std::nullopt;
}

void TaskbarButton::SetPlaying(const bool bInPlaying, const bool bInHasTrack) {
    if (bInPlaying == bPlaying && bInHasTrack == bHasTrack) {
        return;
    }
    bPlaying = bInPlaying;
    bHasTrack = bInHasTrack;
    UpdateButtons();
}

void TaskbarButton::SetProgress(const ProgressState State, const std::uint64_t Completed, const std::uint64_t Total) {
    const ProgressState Effective = Total == 0 ? ProgressState::None : State;
    if (Effective == LastState && Completed == LastCompleted && Total == LastTotal) {
        return;
    }
    const bool bStateChanged = Effective != LastState;
    LastState = Effective;
    LastCompleted = Completed;
    LastTotal = Total;
    if (!Taskbar) {
        return;
    }
    const HWND Window = static_cast<HWND>(Hwnd);
    switch (Effective) {
        case ProgressState::None:
            AsTaskbar(Taskbar)->SetProgressState(Window, TBPF_NOPROGRESS);
            return;
        case ProgressState::Normal:
        case ProgressState::Paused:
            if (bStateChanged) {
                AsTaskbar(Taskbar)->SetProgressState(Window, Effective == ProgressState::Normal ? TBPF_NORMAL : TBPF_PAUSED);
            }
            AsTaskbar(Taskbar)->SetProgressValue(Window, std::min(Completed, Total), Total);
            return;
    }
}

} // namespace unsignedhx
