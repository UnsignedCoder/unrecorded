#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace unsignedhx {
    /** @brief The Authenticode signer of a file, as WinVerifyTrust reports it. */
    struct SignerInfo {
        /** True when the signature verified (trusted chain, file unmodified). */
        bool bVerified = false;
        /** Leaf certificate subject (simple display name), empty when unsigned. */
        std::string Subject;
        /** Leaf certificate SHA-1 thumbprint, lower-case hex, empty when unsigned. */
        std::string Thumbprint;
    };

    /** @brief Who a process is, as far as Windows can tell us. */
    struct ProcessIdentity {
        /** Process id. */
        std::uint32_t ProcessId = 0;
        /** Full image path (`QueryFullProcessImageNameW`). */
        std::wstring ImagePath;
        /** Windows session. */
        std::uint32_t SessionId = 0;
        /** Owner's SID ("S-1-5-21-…"), empty if the token can't be read. */
        std::wstring UserSid;
        /** Creation time (FILETIME as 100 ns ticks), to defeat PID reuse in parent checks. */
        std::uint64_t CreationTime = 0;
    };

    /**
     * @brief Small Win32 helpers shared by the pipe server (engine) and the shim.
     *
     * Compiled into both: `engine/Private/Platform/Win/ProcessIdentity.cpp` depends on nothing
     * but Win32 (no logging, no engine types) so the static-CRT shim can link the same file.
     */
    namespace ProcessInfo {
        /**
         * @brief Identity of a running process (query-limited access only).
         * @return nullopt if the process is gone or not ours to query.
         */
        std::optional<ProcessIdentity> Identify(std::uint32_t ProcessId);
        /**
         * @brief The parent of a process, checked against PID reuse: the parent must have been
         *        created before the child. nullopt when it exited or the id was reused.
         */
        std::optional<ProcessIdentity> Parent(const ProcessIdentity& Child);
        /** @brief This process. */
        ProcessIdentity Self();
        /** @brief Authenticode check of a file (WinVerifyTrust, no revocation fetch: see ADR-0114). */
        SignerInfo VerifySigner(const std::wstring& FilePath);
        /** @brief Case-insensitive path equality (ordinal, after expanding to the long form). */
        bool SamePath(const std::wstring& A, const std::wstring& B);
        /** @brief File name part of a path. */
        std::wstring FileName(const std::wstring& Path);
        /** @brief Directory part of a path (no trailing separator). */
        std::wstring Directory(const std::wstring& Path);
        /** @brief UTF-16 → UTF-8. */
        std::string ToUtf8(const std::wstring& Text);
        /** @brief UTF-8 → UTF-16 (invalid sequences become U+FFFD). */
        std::wstring FromUtf8(const std::string& Text);
    } // namespace ProcessInfo
} // namespace unsignedhx
