#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/Public/Mcp/ShimProtocol.h"

/**
 * The Windows half of the shim contract: executable names and the named-pipe name. Wide strings
 * on purpose, since every user passes them straight to Win32 (`CreateNamedPipeW`, image path
 * checks); the MCP transport has no Android counterpart (ADR-0262, ADR-0265).
 *
 * Header-only and dependency-free, like ShimProtocol.h: the static-CRT shim includes it.
 */
namespace unsignedhx::ShimProtocol {
    /** @brief File name of the app executable the shim accepts as the pipe server. */
    inline constexpr const wchar_t* AppImageName = L"Unrecorded.exe";
    /** @brief File name of the shim, which the app accepts as the pipe client. */
    inline constexpr const wchar_t* ShimImageName = L"unrecorded-mcp.exe";

    /** @brief FNV-1a 64 over UTF-16 code units, lower-cased ASCII. Stable across builds; not a security hash. */
    inline std::uint64_t Fnv1a64Lower(const std::wstring_view Text) {
        std::uint64_t Hash = 0xcbf29ce484222325ull;
        for (wchar_t C : Text) {
            if (C >= L'A' && C <= L'Z') {
                C = static_cast<wchar_t>(C - L'A' + L'a');
            }
            Hash ^= static_cast<std::uint16_t>(C);
            Hash *= 0x100000001b3ull;
        }
        return Hash;
    }

    /** @brief 16 lower-case hex digits. */
    inline std::wstring Hex64(const std::uint64_t Value) {
        static constexpr wchar_t Digits[] = L"0123456789abcdef";
        std::wstring Out(16, L'0');
        for (int I = 15; I >= 0; --I) {
            Out[static_cast<std::size_t>(I)] = Digits[(Value >> ((15 - I) * 4)) & 0xF];
        }
        return Out;
    }

    /**
     * @brief The pipe name: `\\.\pipe\unrecorded-mcp-<user SID>-<session id>`, plus
     *        `-<hash of the data folder>` when `YTM_DESKTOP_HOME` relocates it (test runs never
     *        talk to the everyday app).
     * @param UserSid "S-1-5-21-…".
     * @param SessionId Windows session id.
     * @param DesktopHome Value of YTM_DESKTOP_HOME, empty when unset.
     */
    inline std::wstring PipeName(const std::wstring& UserSid, const std::uint32_t SessionId, const std::wstring& DesktopHome) {
        std::wstring Name = L"\\\\.\\pipe\\unrecorded-mcp-" + UserSid + L"-" + std::to_wstring(SessionId);
        if (!DesktopHome.empty()) {
            Name += L"-" + Hex64(Fnv1a64Lower(DesktopHome));
        }
        return Name;
    }

} // namespace unsignedhx::ShimProtocol
