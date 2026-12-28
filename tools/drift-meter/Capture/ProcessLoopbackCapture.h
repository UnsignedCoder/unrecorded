#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "engine/Public/Core/Result.h"
#include "tools/drift-meter/Analysis/WavFile.h"

namespace unsignedhx {
    /** @brief What happened while capturing one process, for the report. */
    struct LoopbackCaptureStats {
        /** Packets received. */
        std::size_t Packets = 0;
        /** Packets flagged AUDCLNT_BUFFERFLAGS_SILENT (written as zeros). */
        std::size_t SilentPackets = 0;
        /** Packets flagged AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY (re-anchored on their QPC stamp). */
        std::size_t Discontinuities = 0;
        /** Packets flagged AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR or with a zero QPC stamp (stamped on arrival instead). */
        std::size_t TimestampErrors = 0;
        /** Times a packet's QPC stamp disagreed with the running sample count by more than the tolerance and was re-placed. */
        std::size_t TimelineCorrections = 0;
        /** Frames written as zeros to fill gaps between packets. */
        std::size_t GapFrames = 0;
    };

    /** @brief One process's capture, placed on the shared QPC time base. */
    struct LoopbackCaptureResult {
        /** Interleaved audio; frame 0 is the shared capture start instant. */
        PcmAudio Audio;
        /** Flags and corrections seen while capturing. */
        LoopbackCaptureStats Stats;
        /** "pid 1234 (Unrecorded.exe)". */
        std::string Description;
    };

    /** @brief Parameters of a two-process capture. */
    struct DualCaptureOptions {
        /** Process (tree) captured as stream A. */
        std::uint32_t PidA = 0;
        /** Process (tree) captured as stream B. */
        std::uint32_t PidB = 0;
        /** Capture length in seconds. */
        double Seconds = 30.0;
        /** Set from another thread (the console Ctrl+C handler) to end the capture early; may be null. */
        const std::atomic<bool>* StopRequested = nullptr;
        /** Print a once-per-second progress line to stderr. */
        bool bShowProgress = true;
    };

    /**
     * @brief WASAPI process-loopback capture of two processes at once, aligned on one clock.
     *
     * Each stream is activated with ActivateAudioInterfaceAsync on
     * VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK and
     * PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE, so only the audio of that process
     * tree is heard. Microsoft documents Windows build 20348 (Windows 11, Server 2022) as the
     * minimum for these activation parameters; Windows 10 2004 (build 19041) often has them
     * too, but that is not guaranteed. Both streams deliver 48 kHz
     * 16-bit stereo, converted by the audio engine.
     *
     * Alignment: every packet carries the QPC instant of its first frame
     * (IAudioCaptureClient::GetBuffer). Packets are placed at
     * (qpc - captureStartQpc) x 48000 frames into their stream's timeline, so frame N of A
     * and frame N of B are the same moment whatever the two streams' packet timing was.
     * Consecutive packets are appended back to back while their stamps agree with the
     * running count to within 2 ms (stamp jitter must not chop the audio); a larger
     * disagreement, a discontinuity flag or a gap re-places the packet on its stamp and
     * fills any hole with zeros. Silent packets are written as zeros; packets with a
     * timestamp error are stamped from the arrival time instead.
     *
     * @note Single-threaded: one loop waits on both streams' events and drains both. Runs on
     *       the calling thread, which must have initialised COM (any apartment).
     * @warning Both PIDs must be separate processes for a meaningful measurement; capturing
     *          the same PID twice is valid and measures the tool's own alignment error (~0).
     */
    class ProcessLoopbackCapture {
    public:
        /**
         * @brief Captures both processes for Options.Seconds (or until StopRequested).
         * @param Options PIDs, duration, stop flag.
         * @return The two captures (A first), or DeviceError / NotFound / InvalidArgument.
         */
        static Result<std::pair<LoopbackCaptureResult, LoopbackCaptureResult>> CaptureBoth(const DualCaptureOptions& Options);

        /**
         * @brief Checks that a process is running and names it.
         * @param Pid Process id.
         * @return "pid 1234 (name.exe)", or NotFound when the process can't be opened or has exited.
         */
        static Result<std::string> DescribeProcess(std::uint32_t Pid);
    };
} // namespace unsignedhx
