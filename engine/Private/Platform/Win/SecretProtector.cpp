#include "engine/Public/Crypto/SecretProtector.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#include <ncrypt.h>

#include "engine/Public/Crypto/AesGcm.h"
#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

namespace {
    constexpr std::uint8_t Magic[4] = {'U', 'N', 'R', 'T'};
    constexpr std::uint8_t EnvelopeVersion = 1;
    constexpr std::uint8_t OaepSha256 = 1;
    constexpr std::uint8_t OaepSha1 = 2;
    constexpr std::size_t MaxPlainBytes = 1024 * 1024;
    constexpr std::size_t MaxKeyNameBytes = 256;
    constexpr std::size_t MaxWrappedBytes = 512;
    constexpr std::size_t MaxBlobBytes = 4 * 1024 * 1024;
    /** A DPAPI blob starts with its version (1) and the DPAPI provider GUID df9d8cd0-1501-11d1-8c7a-00c04fc297eb. */
    constexpr std::uint8_t DpapiPrefix[] = {0x01, 0x00, 0x00, 0x00, 0xD0, 0x8C, 0x9D, 0xDF, 0x01, 0x15, 0xD1, 0x11, 0x8C, 0x7A, 0x00, 0xC0, 0x4F, 0xC2, 0x97, 0xEB};

    /** Closes an NCrypt handle on scope exit. */
    struct NcryptHandle {
        NCRYPT_HANDLE Value = 0;
        ~NcryptHandle() {
            if (Value) {
                NCryptFreeObject(Value);
            }
        }
    };

    /**
     * Key names come back from files we read: a closed ASCII charset keeps them plain identifiers.
     * The limit is in envelope bytes, where the name is stored as UTF-16 (two bytes a character).
     */
    bool IsValidKeyName(const std::string_view Name) {
        if (Name.empty() || Name.size() * sizeof(char16_t) > MaxKeyNameBytes) {
            return false;
        }
        for (const char C : Name) {
            const bool bOk = (C >= '0' && C <= '9') || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || C == '-' || C == '.' || C == '_';
            if (!bOk) {
                return false;
            }
        }
        return true;
    }

    /** A valid (ASCII) key name as the wide string CNG takes and the envelope stores. */
    std::wstring WideKeyName(const std::string_view Name) { return std::wstring(Name.begin(), Name.end()); }

    /** UTF-8 to UTF-16 for the DPAPI description (not secret, shown by nothing we ship). */
    std::wstring WideText(const std::string_view Text) {
        if (Text.empty()) {
            return {};
        }
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
        std::wstring Out(static_cast<std::size_t>(Size > 0 ? Size : 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
        return Out;
    }

    /** True for the errors that mean "this key is gone for good" rather than "the TPM is busy/failing". */
    bool IsPermanentKeyError(const SECURITY_STATUS Status) { return Status == NTE_BAD_KEYSET || Status == NTE_NO_KEY || Status == NTE_NOT_FOUND; }

    /** Opens the user-scoped TPM key Name; with bCreate, creates it (RSA-2048, decrypt only) when missing. */
    Result<void> OpenTpmKey(const std::wstring& Name, const bool bCreate, NcryptHandle& OutProvider, NcryptHandle& OutKey) {
        NCRYPT_PROV_HANDLE Provider = 0;
        if (const SECURITY_STATUS Status = NCryptOpenStorageProvider(&Provider, MS_PLATFORM_CRYPTO_PROVIDER, 0); Status != ERROR_SUCCESS) {
            return MakeError(ErrorCode::DeviceError, std::format("no TPM key storage provider (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        OutProvider.Value = Provider;
        NCRYPT_KEY_HANDLE Key = 0;
        SECURITY_STATUS Status = NCryptOpenKey(Provider, &Key, Name.c_str(), 0, NCRYPT_SILENT_FLAG);
        if (Status == ERROR_SUCCESS) {
            OutKey.Value = Key;
            return {};
        }
        if (!IsPermanentKeyError(Status)) {
            return MakeError(ErrorCode::DeviceError, std::format("cannot open the TPM key (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        if (!bCreate) {
            return MakeError(ErrorCode::CryptoError, "the TPM key that protected this secret no longer exists (TPM cleared or another machine)");
        }
        Status = NCryptCreatePersistedKey(Provider, &Key, BCRYPT_RSA_ALGORITHM, Name.c_str(), 0, 0);
        if (Status != ERROR_SUCCESS) {
            return MakeError(ErrorCode::DeviceError, std::format("cannot create a TPM key (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        OutKey.Value = Key;
        DWORD Length = 2048;
        DWORD Usage = NCRYPT_ALLOW_DECRYPT_FLAG;
        if (NCryptSetProperty(Key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&Length), sizeof(Length), NCRYPT_SILENT_FLAG) != ERROR_SUCCESS ||
            NCryptSetProperty(Key, NCRYPT_KEY_USAGE_PROPERTY, reinterpret_cast<PBYTE>(&Usage), sizeof(Usage), NCRYPT_SILENT_FLAG) != ERROR_SUCCESS) {
            NCryptDeleteKey(Key, 0);
            OutKey.Value = 0;
            return MakeError(ErrorCode::DeviceError, "cannot configure the TPM key");
        }
        if (Status = NCryptFinalizeKey(Key, NCRYPT_SILENT_FLAG); Status != ERROR_SUCCESS) {
            NCryptDeleteKey(Key, 0);
            OutKey.Value = 0;
            return MakeError(ErrorCode::DeviceError, std::format("cannot finalise the TPM key (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        return {};
    }

    /** RSA-OAEP through NCrypt; bEncrypt picks the direction. */
    Result<std::vector<std::uint8_t>> RsaOaep(NCRYPT_KEY_HANDLE Key, const bool bEncrypt, const std::uint8_t OaepId, std::span<const std::uint8_t> In) {
        BCRYPT_OAEP_PADDING_INFO Padding{OaepId == OaepSha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_SHA1_ALGORITHM, nullptr, 0};
        const auto Run = [&](PBYTE Out, DWORD OutSize, DWORD* OutBytes) {
            return bEncrypt ? NCryptEncrypt(Key, const_cast<PBYTE>(In.data()), static_cast<DWORD>(In.size()), &Padding, Out, OutSize, OutBytes, NCRYPT_PAD_OAEP_FLAG | NCRYPT_SILENT_FLAG)
                            : NCryptDecrypt(Key, const_cast<PBYTE>(In.data()), static_cast<DWORD>(In.size()), &Padding, Out, OutSize, OutBytes, NCRYPT_PAD_OAEP_FLAG | NCRYPT_SILENT_FLAG);
        };
        DWORD Size = 0;
        if (const SECURITY_STATUS Status = Run(nullptr, 0, &Size); Status != ERROR_SUCCESS || Size == 0 || Size > MaxWrappedBytes) {
            return MakeError(ErrorCode::DeviceError, std::format("TPM RSA sizing failed (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        std::vector<std::uint8_t> Out(Size);
        if (const SECURITY_STATUS Status = Run(Out.data(), Size, &Size); Status != ERROR_SUCCESS) {
            SecureZeroMemory(Out.data(), Out.size());
            // A decrypt that fails on a key we opened is a wrong/tampered wrap, not a busy TPM.
            const ErrorCode Code = !bEncrypt && (Status == NTE_BAD_DATA || Status == NTE_INVALID_PARAMETER) ? ErrorCode::CryptoError : ErrorCode::DeviceError;
            return MakeError(Code, std::format("TPM RSA operation failed (0x{:08X})", static_cast<std::uint32_t>(Status)));
        }
        Out.resize(Size);
        return Out;
    }

    void PutU16(std::vector<std::uint8_t>& Out, const std::size_t Value) {
        Out.push_back(static_cast<std::uint8_t>(Value & 0xFF));
        Out.push_back(static_cast<std::uint8_t>((Value >> 8) & 0xFF));
    }

    /** Bounds-checked reader over the envelope. */
    struct Reader {
        std::span<const std::uint8_t> Data;
        std::size_t Offset = 0;
        bool Take(const std::size_t Count, std::span<const std::uint8_t>& Out) {
            if (Count > Data.size() - Offset) {
                return false;
            }
            Out = Data.subspan(Offset, Count);
            Offset += Count;
            return true;
        }
        bool U16(std::size_t& Out) {
            std::span<const std::uint8_t> Bytes;
            if (!Take(2, Bytes)) {
                return false;
            }
            Out = static_cast<std::size_t>(Bytes[0]) | (static_cast<std::size_t>(Bytes[1]) << 8);
            return true;
        }
    };
} // namespace

SecretProtector::SecretProtector(const std::string_view InEntropy, SecretProtectorOptions InOptions) : Entropy(InEntropy), Options(std::move(InOptions)) {
    if (Options.KeyName.empty()) {
        Options.KeyName = DefaultKeyName();
    }
}

std::string SecretProtector::DefaultKeyName() {
    std::string Name = "Unrecorded-SecretWrap-v1";
    wchar_t* Home = nullptr;
    std::size_t Length = 0;
    if (_wdupenv_s(&Home, &Length, L"YTM_DESKTOP_HOME") == 0 && Home && *Home) {
        const std::filesystem::path HomePath(Home);
        const std::u8string Utf8 = HomePath.u8string();
        const std::string Hex = Hash::ToHex(Hash::Sha256(std::string_view(reinterpret_cast<const char*>(Utf8.data()), Utf8.size()))).substr(0, 16);
        Name += "-home-" + Hex;
    }
    free(Home);
    return Name;
}

bool SecretProtector::WillUseTpm() const {
    if (!Options.bUseTpm || !IsValidKeyName(Options.KeyName)) {
        return false;
    }
    NcryptHandle Provider;
    NcryptHandle Key;
    return OpenTpmKey(WideKeyName(Options.KeyName), true, Provider, Key).has_value();
}

SecretFormat SecretProtector::DetectFormat(const std::span<const std::uint8_t> Blob) {
    if (Blob.size() >= sizeof(Magic) && std::memcmp(Blob.data(), Magic, sizeof(Magic)) == 0) {
        return SecretFormat::TpmWrapped;
    }
    if (Blob.size() >= sizeof(DpapiPrefix) && std::memcmp(Blob.data(), DpapiPrefix, sizeof(DpapiPrefix)) == 0) {
        return SecretFormat::DpapiOnly;
    }
    return SecretFormat::Unknown;
}

Result<std::vector<std::uint8_t>> SecretProtector::Protect(const std::span<const std::uint8_t> Plain, const std::string_view Description) const {
    if (Plain.size() > MaxPlainBytes) {
        return MakeError(ErrorCode::InvalidArgument, "secret too large");
    }
    // Layer 1, always: DPAPI binds the secret to this Windows user.
    DATA_BLOB In{static_cast<DWORD>(Plain.size()), const_cast<BYTE*>(Plain.data())};
    DATA_BLOB EntropyBlob{static_cast<DWORD>(Entropy.size()), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy.data()))};
    DATA_BLOB Out{};
    const std::wstring WideDescription = WideText(Description);
    if (!CryptProtectData(&In, WideDescription.c_str(), &EntropyBlob, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out)) {
        return MakeError(ErrorCode::CryptoError, std::format("CryptProtectData failed ({})", GetLastError()));
    }
    std::vector<std::uint8_t> Dpapi(Out.pbData, Out.pbData + Out.cbData);
    LocalFree(Out.pbData);

    // Layer 2, when possible: bind it to this machine's TPM as well.
    if (!Options.bUseTpm || !IsValidKeyName(Options.KeyName)) {
        return Dpapi;
    }
    NcryptHandle Provider;
    NcryptHandle Key;
    if (Result<void> Opened = OpenTpmKey(WideKeyName(Options.KeyName), true, Provider, Key); !Opened) {
        return Dpapi; // no usable TPM: DPAPI-only, exactly as before ADR-0140
    }
    Result<std::vector<std::uint8_t>> DataKey = AesGcm::RandomBytes(AesGcm::KeyBytes);
    Result<std::vector<std::uint8_t>> Nonce = AesGcm::RandomBytes(AesGcm::NonceBytes);
    if (!DataKey || !Nonce) {
        return MakeError(ErrorCode::CryptoError, "random generator failed");
    }
    // Prefer OAEP-SHA-256; some TPM 2.0 firmware only offers SHA-1 OAEP (still sound for key wrapping).
    std::uint8_t OaepId = OaepSha256;
    Result<std::vector<std::uint8_t>> Wrapped = RsaOaep(static_cast<NCRYPT_KEY_HANDLE>(Key.Value), true, OaepId, *DataKey);
    if (!Wrapped) {
        OaepId = OaepSha1;
        Wrapped = RsaOaep(static_cast<NCRYPT_KEY_HANDLE>(Key.Value), true, OaepId, *DataKey);
    }
    if (!Wrapped) {
        SecureZeroMemory(DataKey->data(), DataKey->size());
        return Dpapi;
    }
    // A wrap we can't unwrap would lose the secret: prove the round trip before relying on it.
    Result<std::vector<std::uint8_t>> Check = RsaOaep(static_cast<NCRYPT_KEY_HANDLE>(Key.Value), false, OaepId, *Wrapped);
    const bool bRoundTrips = Check && Check->size() == DataKey->size() && std::memcmp(Check->data(), DataKey->data(), DataKey->size()) == 0;
    if (Check) {
        SecureZeroMemory(Check->data(), Check->size());
    }
    if (!bRoundTrips) {
        SecureZeroMemory(DataKey->data(), DataKey->size());
        return Dpapi;
    }

    std::vector<std::uint8_t> Envelope(std::begin(Magic), std::end(Magic));
    Envelope.push_back(EnvelopeVersion);
    Envelope.push_back(OaepId);
    // The name is stored as UTF-16 (the format since ADR-0140; wchar_t is UTF-16 on Windows).
    const std::wstring WideName = WideKeyName(Options.KeyName);
    const std::size_t NameBytes = WideName.size() * sizeof(wchar_t);
    PutU16(Envelope, NameBytes);
    const auto* NameData = reinterpret_cast<const std::uint8_t*>(WideName.data());
    Envelope.insert(Envelope.end(), NameData, NameData + NameBytes);
    PutU16(Envelope, Wrapped->size());
    Envelope.insert(Envelope.end(), Wrapped->begin(), Wrapped->end());
    const std::vector<std::uint8_t> Aad = Envelope;

    Result<AesGcm> Cipher = AesGcm::Create(*DataKey);
    SecureZeroMemory(DataKey->data(), DataKey->size());
    if (!Cipher) {
        return std::unexpected(Cipher.error());
    }
    Result<std::vector<std::uint8_t>> Sealed = Cipher->Seal(*Nonce, Aad, Dpapi);
    if (!Sealed) {
        return std::unexpected(Sealed.error());
    }
    Envelope.insert(Envelope.end(), Nonce->begin(), Nonce->end());
    Envelope.insert(Envelope.end(), Sealed->begin(), Sealed->end());
    return Envelope;
}

Result<SecretProtector::Unprotected> SecretProtector::Unprotect(const std::span<const std::uint8_t> Blob) const {
    if (Blob.empty() || Blob.size() > MaxBlobBytes) {
        return MakeError(ErrorCode::CryptoError, "protected secret is empty or implausibly large");
    }
    const SecretFormat Format = DetectFormat(Blob);
    std::vector<std::uint8_t> Dpapi;
    switch (Format) {
        case SecretFormat::Unknown:
        case SecretFormat::KeystoreWrapped: // Android's format; DetectFormat never reports it here
            return MakeError(ErrorCode::CryptoError, "not a protected secret");
        case SecretFormat::DpapiOnly:
            Dpapi.assign(Blob.begin(), Blob.end());
            break;
        case SecretFormat::TpmWrapped: {
            Reader Read{Blob, sizeof(Magic)};
            std::span<const std::uint8_t> Header;
            std::span<const std::uint8_t> NameSpan;
            std::span<const std::uint8_t> WrappedSpan;
            std::span<const std::uint8_t> NonceSpan;
            std::size_t NameBytes = 0;
            std::size_t WrappedBytes = 0;
            if (!Read.Take(2, Header) || Header[0] != EnvelopeVersion || (Header[1] != OaepSha256 && Header[1] != OaepSha1) || !Read.U16(NameBytes) ||
                NameBytes == 0 || NameBytes > MaxKeyNameBytes || NameBytes % sizeof(wchar_t) != 0 || !Read.Take(NameBytes, NameSpan) || !Read.U16(WrappedBytes) ||
                WrappedBytes == 0 || WrappedBytes > MaxWrappedBytes || !Read.Take(WrappedBytes, WrappedSpan)) {
                return MakeError(ErrorCode::CryptoError, "protected secret header is malformed");
            }
            const std::size_t AadBytes = Read.Offset;
            if (!Read.Take(AesGcm::NonceBytes, NonceSpan) || Blob.size() - Read.Offset < AesGcm::TagBytes) {
                return MakeError(ErrorCode::CryptoError, "protected secret is truncated");
            }
            std::wstring Name(NameBytes / sizeof(wchar_t), L'\0');
            std::memcpy(Name.data(), NameSpan.data(), NameBytes);
            std::string Narrow;
            for (const wchar_t C : Name) {
                Narrow.push_back(C < 0x80 ? static_cast<char>(C) : '?'); // '?' fails the charset check below
            }
            if (!IsValidKeyName(Narrow)) {
                return MakeError(ErrorCode::CryptoError, "protected secret names an invalid key");
            }
            NcryptHandle Provider;
            NcryptHandle Key;
            if (Result<void> Opened = OpenTpmKey(Name, false, Provider, Key); !Opened) {
                return std::unexpected(Opened.error());
            }
            Result<std::vector<std::uint8_t>> DataKey = RsaOaep(static_cast<NCRYPT_KEY_HANDLE>(Key.Value), false, Header[1], WrappedSpan);
            if (!DataKey) {
                return std::unexpected(DataKey.error());
            }
            if (DataKey->size() != AesGcm::KeyBytes) {
                SecureZeroMemory(DataKey->data(), DataKey->size());
                return MakeError(ErrorCode::CryptoError, "protected secret key has the wrong size");
            }
            Result<AesGcm> Cipher = AesGcm::Create(*DataKey);
            SecureZeroMemory(DataKey->data(), DataKey->size());
            if (!Cipher) {
                return std::unexpected(Cipher.error());
            }
            Result<std::vector<std::uint8_t>> Opened = Cipher->Open(NonceSpan, Blob.first(AadBytes), Blob.subspan(Read.Offset));
            if (!Opened) {
                return MakeError(ErrorCode::CryptoError, "protected secret was modified");
            }
            Dpapi = std::move(*Opened);
            break;
        }
    }

    DATA_BLOB In{static_cast<DWORD>(Dpapi.size()), Dpapi.data()};
    DATA_BLOB EntropyBlob{static_cast<DWORD>(Entropy.size()), reinterpret_cast<BYTE*>(const_cast<char*>(Entropy.data()))};
    DATA_BLOB Out{};
    if (!CryptUnprotectData(&In, nullptr, &EntropyBlob, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out)) {
        return MakeError(ErrorCode::CryptoError, std::format("cannot decrypt ({}): a different Windows user, or the file was tampered with", GetLastError()));
    }
    Unprotected Result{.Plain = std::vector<std::uint8_t>(Out.pbData, Out.pbData + Out.cbData), .Format = Format};
    SecureZeroMemory(Out.pbData, Out.cbData);
    LocalFree(Out.pbData);
    return Result;
}

Result<void> SecretProtector::DeleteTpmKey(const std::string& Name) {
    if (!IsValidKeyName(Name)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid key name");
    }
    NcryptHandle Provider;
    NcryptHandle Key;
    Result<void> Opened = OpenTpmKey(WideKeyName(Name), false, Provider, Key);
    if (!Opened) {
        return Opened.error().Code == ErrorCode::CryptoError ? Result<void>{} : Opened; // already gone
    }
    if (const SECURITY_STATUS Status = NCryptDeleteKey(static_cast<NCRYPT_KEY_HANDLE>(Key.Value), 0); Status != ERROR_SUCCESS) {
        return MakeError(ErrorCode::DeviceError, std::format("cannot delete the TPM key (0x{:08X})", static_cast<std::uint32_t>(Status)));
    }
    Key.Value = 0; // NCryptDeleteKey frees the handle
    return {};
}

} // namespace unsignedhx
