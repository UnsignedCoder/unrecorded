#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace unsignedhx {
    /**
     * @brief The app's taskbar button: a thumbnail toolbar (previous, play/pause, next) and
     *        track progress on the button (plan 9.4), through ITaskbarList3.
     *
     * Windows sends the registered "TaskbarButtonCreated" message to the window when its button
     * exists (and again after Explorer restarts); buttons can only be added after that, and only
     * once per button. The app's native event filter forwards the window's messages to
     * HandleMessage(), which also turns THBN_CLICKED into a Button.
     *
     * Progress is deliberately quiet: the normal (green) bar while playing, the paused (yellow)
     * bar when paused, nothing when stopped.
     *
     * @note GUI thread only (COM STA). Icons are HICONs owned by the caller.
     */
    class TaskbarButton {
    public:
        /** Toolbar buttons. */
        enum class Button { Previous = 0, PlayPause = 1, Next = 2 };
        /** Progress look. */
        enum class ProgressState { None, Normal, Paused };

        /** HICONs for the toolbar (owned by the caller, alive as long as this). */
        struct Icons {
            /** Previous. */
            void* Previous = nullptr;
            /** Play (shown while paused). */
            void* Play = nullptr;
            /** Pause (shown while playing). */
            void* Pause = nullptr;
            /** Next. */
            void* Next = nullptr;
        };

        /**
         * @param InHwnd The app's top-level window.
         * @param InIcons Toolbar icons.
         */
        TaskbarButton(void* InHwnd, Icons InIcons);
        ~TaskbarButton();
        TaskbarButton(const TaskbarButton&) = delete;
        TaskbarButton& operator=(const TaskbarButton&) = delete;

        /**
         * @brief Feeds one window message.
         * @return The toolbar button that was clicked, if this message was such a click.
         */
        std::optional<Button> HandleMessage(void* Hwnd, std::uint32_t Message, std::uintptr_t WParam);

        /** @brief Play/pause icon and tooltips. Also enables the buttons (they start disabled until a track loads). */
        void SetPlaying(bool bPlaying, bool bHasTrack);
        /** @brief Position on the button (Total 0 or state None clears it). */
        void SetProgress(ProgressState State, std::uint64_t Completed, std::uint64_t Total);

    private:
        /** (Re)creates ITaskbarList3 and adds the buttons, once the taskbar announced the button. */
        void Initialise();
        /** Pushes the buttons' current icons, tooltips and flags. */
        void UpdateButtons();

        /** Our window (HWND). */
        void* Hwnd = nullptr;
        /** Icons. */
        Icons ButtonIcons;
        /** ITaskbarList3*, or null until TaskbarButtonCreated. */
        void* Taskbar = nullptr;
        /** "TaskbarButtonCreated" message id. */
        std::uint32_t ButtonCreatedMessage = 0;
        /** ThumbBarAddButtons succeeded for the current taskbar. */
        bool bButtonsAdded = false;
        /** Current play state (icon). */
        bool bPlaying = false;
        /** A track is loaded (buttons enabled). */
        bool bHasTrack = false;
        /** Last progress pushed (skip redundant calls). */
        ProgressState LastState = ProgressState::None;
        /** Last completed value pushed. */
        std::uint64_t LastCompleted = 0;
        /** Last total value pushed. */
        std::uint64_t LastTotal = 0;
    };
} // namespace unsignedhx
