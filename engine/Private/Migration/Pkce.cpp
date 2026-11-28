#include "engine/Public/Migration/Pkce.h"

#include <algorithm>
#include <array>
#include <vector>

#include <windows.h>
#include <bcrypt.h>

#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx::Pkce {

std::string Base64Url(const std::span<const std::uint8_t> Bytes) {
    static constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string Out;
    Out.reserve((Bytes.size() * 4 + 2) / 3);
    std::size_t I = 0;
    for (; I + 2 < Bytes.size(); I += 3) {
        const std::uint32_t V = (static_cast<std::uint32_t>(Bytes[I]) << 16) | (static_cast<std::uint32_t>(Bytes[I + 1]) << 8) | Bytes[I + 2];
        Out.push_back(Alphabet[(V >> 18) & 63]);
        Out.push_back(Alphabet[(V >> 12) & 63]);
        Out.push_back(Alphabet[(V >> 6) & 63]);
        Out.push_back(Alphabet[V & 63]);
    }
    const std::size_t Rest = Bytes.size() - I;
    if (Rest == 1) {
        const std::uint32_t V = static_cast<std::uint32_t>(Bytes[I]) << 16;
        Out.push_back(Alphabet[(V >> 18) & 63]);
        Out.push_back(Alphabet[(V >> 12) & 63]);
    } else if (Rest == 2) {
        const std::uint32_t V = (static_cast<std::uint32_t>(Bytes[I]) << 16) | (static_cast<std::uint32_t>(Bytes[I + 1]) << 8);
        Out.push_back(Alphabet[(V >> 18) & 63]);
        Out.push_back(Alphabet[(V >> 12) & 63]);
        Out.push_back(Alphabet[(V >> 6) & 63]);
    }
    return Out;
}

Result<void> RandomBytes(const std::span<std::uint8_t> Out) {
    if (Out.empty()) {
        return {};
    }
    const NTSTATUS Status = BCryptGenRandom(nullptr, Out.data(), static_cast<ULONG>(Out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (!BCRYPT_SUCCESS(Status)) {
        return MakeError(ErrorCode::CryptoError, "the system random number generator failed");
    }
    return {};
}

Result<std::string> MakeVerifier() {
    std::array<std::uint8_t, 48> Bytes{};
    if (Result<void> R = RandomBytes(Bytes); !R) {
        return std::unexpected(R.error());
    }
    std::string Verifier = Base64Url(Bytes);
    SecureZeroMemory(Bytes.data(), Bytes.size());
    return Verifier;
}

std::string ChallengeS256(const std::string_view Verifier) {
    const std::array<std::uint8_t, 32> Digest = Hash::Sha256(Verifier);
    return Base64Url(Digest);
}

Result<std::string> MakeState() {
    std::array<std::uint8_t, 32> Bytes{};
    if (Result<void> R = RandomBytes(Bytes); !R) {
        return std::unexpected(R.error());
    }
    return Base64Url(Bytes);
}

bool IsValidVerifier(const std::string_view Verifier) {
    return Verifier.size() >= 43 && Verifier.size() <= 128 && std::ranges::all_of(Verifier, [](const char C) {
               return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '-' || C == '.' || C == '_' || C == '~';
           });
}

bool ConstantTimeEquals(const std::string_view A, const std::string_view B) {
    if (A.size() != B.size()) {
        return false;
    }
    unsigned char Diff = 0;
    for (std::size_t I = 0; I < A.size(); ++I) {
        Diff |= static_cast<unsigned char>(A[I] ^ B[I]);
    }
    return Diff == 0;
}

std::string FormEncode(const std::string_view Value) {
    static constexpr char Hex[] = "0123456789ABCDEF";
    std::string Out;
    for (const char C : Value) {
        const auto U = static_cast<unsigned char>(C);
        if ((U >= 'a' && U <= 'z') || (U >= 'A' && U <= 'Z') || (U >= '0' && U <= '9') || U == '-' || U == '.' || U == '_' || U == '~') {
            Out.push_back(C);
        } else {
            Out.push_back('%');
            Out.push_back(Hex[U >> 4]);
            Out.push_back(Hex[U & 15]);
        }
    }
    return Out;
}

std::string FormDecode(const std::string_view Value) {
    const auto HexValue = [](const char C) -> int {
        if (C >= '0' && C <= '9') {
            return C - '0';
        }
        if (C >= 'a' && C <= 'f') {
            return C - 'a' + 10;
        }
        if (C >= 'A' && C <= 'F') {
            return C - 'A' + 10;
        }
        return -1;
    };
    std::string Out;
    for (std::size_t I = 0; I < Value.size(); ++I) {
        const char C = Value[I];
        if (C == '+') {
            Out.push_back(' ');
        } else if (C == '%' && I + 2 < Value.size() && HexValue(Value[I + 1]) >= 0 && HexValue(Value[I + 2]) >= 0) {
            Out.push_back(static_cast<char>(HexValue(Value[I + 1]) * 16 + HexValue(Value[I + 2])));
            I += 2;
        } else {
            Out.push_back(C);
        }
    }
    return Out;
}

} // namespace unsignedhx::Pkce
