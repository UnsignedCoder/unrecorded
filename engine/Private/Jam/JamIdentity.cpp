#include "engine/Public/Jam/JamIdentity.h"

#include <cstring>
#include <format>
#include <fstream>

#include <windows.h>
#include <bcrypt.h>
#include <dpapi.h>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    // App-specific DPAPI entropy (not a secret; see CredentialStore).
    constexpr char Entropy[] = "unsignedhx.unrecorded.jam-key.v1";
    constexpr std::uint8_t FileVersion = 1;

    DATA_BLOB EntropyBlob() { return DATA_BLOB{static_cast<DWORD>(sizeof(Entropy) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy))}; }

    int DecodeChar(const char C) {
        if (C >= 'A' && C <= 'Z') {
            return C - 'A';
        }
        if (C >= 'a' && C <= 'z') {
            return C - 'a' + 26;
        }
        if (C >= '0' && C <= '9') {
            return C - '0' + 52;
        }
        if (C == '-') {
            return 62;
        }
        if (C == '_') {
            return 63;
        }
        return -1;
    }
} // namespace

std::string Base64UrlEncode(const std::span<const std::uint8_t> Bytes) {
    std::string Out;
    Out.reserve((Bytes.size() * 4 + 2) / 3);
    std::size_t I = 0;
    for (; I + 3 <= Bytes.size(); I += 3) {
        const std::uint32_t V = (std::uint32_t{Bytes[I]} << 16) | (std::uint32_t{Bytes[I + 1]} << 8) | Bytes[I + 2];
        Out += Alphabet[(V >> 18) & 63];
        Out += Alphabet[(V >> 12) & 63];
        Out += Alphabet[(V >> 6) & 63];
        Out += Alphabet[V & 63];
    }
    if (const std::size_t Rest = Bytes.size() - I; Rest == 1) {
        const std::uint32_t V = std::uint32_t{Bytes[I]} << 16;
        Out += Alphabet[(V >> 18) & 63];
        Out += Alphabet[(V >> 12) & 63];
    } else if (Rest == 2) {
        const std::uint32_t V = (std::uint32_t{Bytes[I]} << 16) | (std::uint32_t{Bytes[I + 1]} << 8);
        Out += Alphabet[(V >> 18) & 63];
        Out += Alphabet[(V >> 12) & 63];
        Out += Alphabet[(V >> 6) & 63];
    }
    return Out;
}

Result<std::vector<std::uint8_t>> Base64UrlDecode(const std::string_view Text) {
    if (Text.size() % 4 == 1) {
        return MakeError(ErrorCode::InvalidArgument, "bad base64url length");
    }
    std::vector<std::uint8_t> Out;
    Out.reserve(Text.size() * 3 / 4);
    std::uint32_t Acc = 0;
    int Bits = 0;
    for (const char C : Text) {
        const int V = DecodeChar(C);
        if (V < 0) {
            return MakeError(ErrorCode::InvalidArgument, "bad base64url character");
        }
        Acc = (Acc << 6) | static_cast<std::uint32_t>(V);
        Bits += 6;
        if (Bits >= 8) {
            Bits -= 8;
            Out.push_back(static_cast<std::uint8_t>((Acc >> Bits) & 0xFF));
        }
    }
    return Out;
}

JamIdentity::~JamIdentity() { SecureZeroMemory(Secret.data(), Secret.size()); }

JamIdentity JamIdentity::FromSeed(const Ed25519::Seed& Seed) {
    JamIdentity Out;
    Out.Secret = Seed;
    const Ed25519::PublicKey Pub = Ed25519::DerivePublicKey(Seed);
    Out.PublicKeyB64 = Base64UrlEncode(Pub);
    return Out;
}

Result<JamIdentity> JamIdentity::CreateEphemeral() {
    Ed25519::Seed Seed{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, Seed.data(), static_cast<ULONG>(Seed.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return MakeError(ErrorCode::CryptoError, "BCryptGenRandom failed");
    }
    JamIdentity Out = FromSeed(Seed);
    SecureZeroMemory(Seed.data(), Seed.size());
    return Out;
}

Result<JamIdentity> JamIdentity::LoadOrCreate(const std::filesystem::path& File) {
    std::error_code Ec;
    if (std::filesystem::exists(File, Ec)) {
        std::ifstream In(File, std::ios::binary);
        std::vector<char> Blob((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        if (Blob.empty() || Blob.size() > 64 * 1024) {
            return MakeError(ErrorCode::CryptoError, "Jam key file is empty or implausibly large");
        }
        DATA_BLOB Input{static_cast<DWORD>(Blob.size()), reinterpret_cast<BYTE*>(Blob.data())};
        DATA_BLOB Entr = EntropyBlob();
        DATA_BLOB Output{};
        if (!CryptUnprotectData(&Input, nullptr, &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output)) {
            return MakeError(ErrorCode::CryptoError, std::format("cannot decrypt the Jam key ({}): another Windows user, or the file was tampered with", GetLastError()));
        }
        const bool bShapeOk = Output.cbData == 33 && Output.pbData[0] == FileVersion;
        Ed25519::Seed Seed{};
        if (bShapeOk) {
            std::memcpy(Seed.data(), Output.pbData + 1, Seed.size());
        }
        SecureZeroMemory(Output.pbData, Output.cbData);
        LocalFree(Output.pbData);
        if (!bShapeOk) {
            return MakeError(ErrorCode::CryptoError, "Jam key file has an unknown format");
        }
        JamIdentity Out = FromSeed(Seed);
        SecureZeroMemory(Seed.data(), Seed.size());
        return Out;
    }

    Result<JamIdentity> Fresh = CreateEphemeral();
    if (!Fresh) {
        return Fresh;
    }
    std::uint8_t Plain[33];
    Plain[0] = FileVersion;
    std::memcpy(Plain + 1, Fresh->Secret.data(), Fresh->Secret.size());
    DATA_BLOB Input{sizeof(Plain), Plain};
    DATA_BLOB Entr = EntropyBlob();
    DATA_BLOB Output{};
    const BOOL bOk = CryptProtectData(&Input, L"Unrecorded Jam key", &Entr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Output);
    SecureZeroMemory(Plain, sizeof(Plain));
    if (!bOk) {
        return MakeError(ErrorCode::CryptoError, std::format("CryptProtectData failed ({})", GetLastError()));
    }
    std::filesystem::create_directories(File.parent_path(), Ec);
    Result<void> Written = WriteFileAtomic(File, std::span<const std::uint8_t>(Output.pbData, Output.cbData));
    LocalFree(Output.pbData);
    if (!Written) {
        return std::unexpected(Written.error());
    }
    YTM_LOG(LogJam, Info, "Created a new Jam key (DPAPI-protected)");
    return Fresh;
}

std::string JamIdentity::HelloSigningInput(const std::string_view SessionId, const std::string_view Nonce, const std::string_view PublicKey) {
    return std::format("unrecorded-jam-v1\nhello\n{}\n{}\n{}", SessionId, Nonce, PublicKey);
}

std::string JamIdentity::SignHello(const std::string_view SessionId, const std::string_view Nonce) const {
    const std::string Input = HelloSigningInput(SessionId, Nonce, PublicKeyB64);
    const Ed25519::Signature Sig =
        Ed25519::Sign(Secret, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Input.data()), Input.size()));
    return Base64UrlEncode(Sig);
}

std::string JamIdentity::ConnectHelloSigningInput(const std::string_view Nonce, const std::string_view PublicKey) {
    return std::format("unrecorded-connect-v1\nhello\n{}\n{}", Nonce, PublicKey);
}

std::string JamIdentity::SignConnectHello(const std::string_view Nonce) const {
    const std::string Input = ConnectHelloSigningInput(Nonce, PublicKeyB64);
    const Ed25519::Signature Sig =
        Ed25519::Sign(Secret, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Input.data()), Input.size()));
    return Base64UrlEncode(Sig);
}

} // namespace unsignedhx
