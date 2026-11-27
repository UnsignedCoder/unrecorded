#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

/**
 * The contract between `unrecorded-mcp.exe` (the stdio shim) and the app's pipe server.
 *
 * Header-only and dependency-free on purpose: the shim is built with the static CRT and without
 * the engine library, and both sides must agree byte for byte.
 *
 * Wire format: newline-delimited UTF-8 JSON in both directions (the MCP stdio framing). The first
 * line from the shim is the hello; the first line from the app is the reply. After an "ok" or
 * "paired" reply, every further line is an MCP JSON-RPC message, relayed unchanged.
 *
 * Hello:  {"unrecorded_mcp_hello":1,"credential":"<64 hex or empty>","shim_version":"x.y.z"}
 * Reply:  {"status":"ok","client_id":"c-…"}
 *         {"status":"paired","client_id":"c-…","credential":"<64 hex>"}   (store it, DPAPI)
 *         {"status":"denied","message":"…"}                               (close)
 *
 * @see docs/ai/AI_AND_MCP.md "Transport and pairing", ADR-0013, ADR-0114
 */
namespace unsignedhx::ShimProtocol {
    /** @brief Hello/reply protocol version. */
    inline constexpr int Version = 1;
    /** @brief Largest line either side accepts (also the MCP message cap). */
    inline constexpr std::size_t MaxLineBytes = 1024 * 1024;
    /** @brief Largest hello or reply line. */
    inline constexpr std::size_t MaxHandshakeBytes = 4096;
    /** @brief Credential length in hex characters (32 random bytes). */
    inline constexpr std::size_t CredentialHexChars = 64;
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

    /** @brief What the shim decides about the pipe server's Authenticode signer. */
    enum class SignerVerdict : std::uint8_t {
        /** Both signed by the same certificate (thumbprints equal). */
        Accept,
        /** Development build only: neither the shim nor the server is signed. */
        AcceptUnsignedDev,
        /** Anything else: unsigned server, different signer, or one side signed and not the other. */
        Reject,
    };

    /**
     * @brief The signer rule (ADR-0114). The server must be signed by **the shim's own signer**.
     *
     * Release builds are signed, so `bAllowUnsignedDev` is false there (the flag is compiled out:
     * `UNRECORDED_MCP_ALLOW_UNSIGNED_DEV` can't be defined together with `YTM_RELEASE_BUILD`).
     * In a development build both binaries are unsigned; only that exact case is accepted, and the
     * shim says so on stderr. A signed shim never accepts an unsigned server, even in dev.
     */
    inline SignerVerdict CheckSigners(const bool bShimSigned, const std::string_view ShimThumbprint, const bool bServerSigned,
                                      const std::string_view ServerThumbprint, const bool bAllowUnsignedDev) {
        if (bShimSigned && bServerSigned && !ShimThumbprint.empty() && ShimThumbprint == ServerThumbprint) {
            return SignerVerdict::Accept;
        }
        if (bAllowUnsignedDev && !bShimSigned && !bServerSigned) {
            return SignerVerdict::AcceptUnsignedDev;
        }
        return SignerVerdict::Reject;
    }

    /** @brief True for exactly CredentialHexChars lower-case hex digits. */
    inline bool IsCredential(const std::string_view Text) {
        if (Text.size() != CredentialHexChars) {
            return false;
        }
        for (const char C : Text) {
            if (!((C >= '0' && C <= '9') || (C >= 'a' && C <= 'f'))) {
                return false;
            }
        }
        return true;
    }
} // namespace unsignedhx::ShimProtocol
