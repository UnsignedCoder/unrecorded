#include "engine/Public/Jam/JamIdentity.h"

#include <cstring>
#include <format>
#include <fstream>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Crypto/SecretProtector.h"
#include "engine/Public/Crypto/SecureMemory.h"

namespace unsignedhx {

namespace {
    constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    // App-specific DPAPI entropy (not a secret; see CredentialStore).
    constexpr char Entropy[] = "unsignedhx.unrecorded.jam-key.v1";
    constexpr std::uint8_t FileVersion = 1;

    /**
     * The key file's protection: SecretProtector without the TPM layer, which on Windows writes
     * and reads exactly the bare DPAPI blob (same entropy) this file always held, so existing
     * keys keep working. On Android it becomes the Keystore (14.1.2, ADR-0251).
     */
    SecretProtector KeyFileProtector() { return SecretProtector(Entropy, SecretProtectorOptions{.bUseTpm = false, .KeyName = {}}); }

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

JamIdentity::~JamIdentity() { SecureMemory::Zero(Secret.data(), Secret.size()); }

JamIdentity JamIdentity::FromSeed(const Ed25519::Seed& Seed) {
    JamIdentity Out;
    Out.Secret = Seed;
    const Ed25519::PublicKey Pub = Ed25519::DerivePublicKey(Seed);
    Out.PublicKeyB64 = Base64UrlEncode(Pub);
    return Out;
}

Result<JamIdentity> JamIdentity::CreateEphemeral() {
    Ed25519::Seed Seed{};
    if (Result<void> Filled = SecureMemory::Random(Seed); !Filled) {
        return std::unexpected(Filled.error());
    }
    JamIdentity Out = FromSeed(Seed);
    SecureMemory::Zero(Seed.data(), Seed.size());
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
        const std::span<const std::uint8_t> Sealed(reinterpret_cast<const std::uint8_t*>(Blob.data()), Blob.size());
        Result<SecretProtector::Unprotected> Opened = KeyFileProtector().Unprotect(Sealed);
        if (!Opened && Opened.error().Code == ErrorCode::KeyLost) {
            // The platform key is gone for good (Android factory reset or restore, ADR-0287): the
            // file can never be opened again. Start over with a new install key, like a fresh install.
            YTM_LOG(LogJam, Warning, "The Jam key's platform key is gone; making a new Jam key");
            std::filesystem::remove(File, Ec);
            return LoadOrCreate(File);
        }
        if (!Opened) {
            return MakeError(ErrorCode::CryptoError, std::format("cannot decrypt the Jam key ({}): another user, or the file was tampered with", Opened.error().Message));
        }
        const bool bShapeOk = Opened->Plain.size() == 33 && Opened->Plain[0] == FileVersion;
        Ed25519::Seed Seed{};
        if (bShapeOk) {
            std::memcpy(Seed.data(), Opened->Plain.data() + 1, Seed.size());
        }
        SecureMemory::Zero(Opened->Plain.data(), Opened->Plain.size());
        if (!bShapeOk) {
            return MakeError(ErrorCode::CryptoError, "Jam key file has an unknown format");
        }
        JamIdentity Out = FromSeed(Seed);
        SecureMemory::Zero(Seed.data(), Seed.size());
        return Out;
    }

    Result<JamIdentity> Fresh = CreateEphemeral();
    if (!Fresh) {
        return Fresh;
    }
    std::uint8_t Plain[33];
    Plain[0] = FileVersion;
    std::memcpy(Plain + 1, Fresh->Secret.data(), Fresh->Secret.size());
    Result<std::vector<std::uint8_t>> Sealed = KeyFileProtector().Protect(std::span<const std::uint8_t>(Plain, sizeof(Plain)), "Unrecorded Jam key");
    SecureMemory::Zero(Plain, sizeof(Plain));
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    std::filesystem::create_directories(File.parent_path(), Ec);
    Result<void> Written = WriteFileAtomic(File, std::span<const std::uint8_t>(*Sealed));
    if (!Written) {
        return std::unexpected(Written.error());
    }
    YTM_LOG(LogJam, Info, "Created a new Jam key (protected by SecretProtector)");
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
