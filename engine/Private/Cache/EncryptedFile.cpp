#include "engine/Public/Cache/EncryptedFile.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>

#include "engine/Public/Core/AtomicFile.h"

namespace unsignedhx {

namespace {
    void PutU32Le(std::uint8_t* P, const std::uint32_t V) { for (int I = 0; I < 4; ++I) { P[I] = static_cast<std::uint8_t>(V >> (8 * I)); } }
    void PutU64Le(std::uint8_t* P, const std::uint64_t V) { for (int I = 0; I < 8; ++I) { P[I] = static_cast<std::uint8_t>(V >> (8 * I)); } }
    std::uint32_t GetU32Le(const std::uint8_t* P) { std::uint32_t V = 0; for (int I = 3; I >= 0; --I) { V = (V << 8) | P[I]; } return V; }
    std::uint64_t GetU64Le(const std::uint8_t* P) { std::uint64_t V = 0; for (int I = 7; I >= 0; --I) { V = (V << 8) | P[I]; } return V; }

    std::array<std::uint8_t, AesGcm::NonceBytes> NonceFor(const std::uint8_t* Prefix, const std::uint64_t Index) {
        std::array<std::uint8_t, AesGcm::NonceBytes> Nonce{};
        std::memcpy(Nonce.data(), Prefix, 8);
        const auto I = static_cast<std::uint32_t>(Index);
        Nonce[8] = static_cast<std::uint8_t>(I >> 24);
        Nonce[9] = static_cast<std::uint8_t>(I >> 16);
        Nonce[10] = static_cast<std::uint8_t>(I >> 8);
        Nonce[11] = static_cast<std::uint8_t>(I);
        return Nonce;
    }

    /** v1: header || index || is_last. v2 appends u16 BE len(id) || id, binding the file to its track. */
    std::vector<std::uint8_t> AadFor(const std::vector<std::uint8_t>& Header, const std::uint64_t Index, const bool bLast, const std::uint8_t Version,
                                     const std::string_view BoundId) {
        std::vector<std::uint8_t> Aad(Header);
        const auto I = static_cast<std::uint32_t>(Index);
        Aad.insert(Aad.end(), {static_cast<std::uint8_t>(I >> 24), static_cast<std::uint8_t>(I >> 16), static_cast<std::uint8_t>(I >> 8),
                               static_cast<std::uint8_t>(I), static_cast<std::uint8_t>(bLast ? 1 : 0)});
        if (Version >= 2) {
            const auto Length = static_cast<std::uint16_t>(BoundId.size());
            Aad.push_back(static_cast<std::uint8_t>(Length >> 8));
            Aad.push_back(static_cast<std::uint8_t>(Length));
            Aad.insert(Aad.end(), BoundId.begin(), BoundId.end());
        }
        return Aad;
    }
} // namespace

Result<std::uint64_t> EncryptedFile::ChunkCount(const std::uint64_t PlainBytes, const std::uint32_t ChunkBytes) {
    if (ChunkBytes == 0) {
        return MakeError(ErrorCode::InvalidArgument, "chunk size is zero");
    }
    const std::uint64_t Chunks = PlainBytes == 0 ? 1 : PlainBytes / ChunkBytes + (PlainBytes % ChunkBytes != 0 ? 1 : 0);
    if (Chunks > MaxChunks) {
        return MakeError(ErrorCode::InvalidArgument, "too many chunks: the u32 chunk index would wrap and repeat a nonce");
    }
    return Chunks;
}

Result<void> EncryptedFile::Write(const std::filesystem::path& Path, const AesGcm& Cipher, const std::string_view BoundId,
                                  const std::span<const std::uint8_t> Plaintext, const std::uint32_t ChunkBytes) {
    if (ChunkBytes < 4096) {
        return MakeError(ErrorCode::InvalidArgument, "chunk too small");
    }
    if (BoundId.empty() || BoundId.size() > MaxBoundIdBytes) {
        return MakeError(ErrorCode::InvalidArgument, "bound id missing or too long");
    }
    const Result<std::uint64_t> CountedChunks = ChunkCount(Plaintext.size(), ChunkBytes);
    if (!CountedChunks) {
        return std::unexpected(CountedChunks.error());
    }
    const Result<std::vector<std::uint8_t>> Prefix = AesGcm::RandomBytes(8);
    if (!Prefix) {
        return std::unexpected(Prefix.error());
    }
    std::vector<std::uint8_t> Header(HeaderBytes, 0);
    std::memcpy(Header.data(), "YTMC", 4);
    Header[4] = CurrentVersion;
    PutU32Le(Header.data() + 8, ChunkBytes);
    PutU64Le(Header.data() + 12, Plaintext.size());
    std::memcpy(Header.data() + 20, Prefix->data(), 8);

    // The writer deletes its temp file on every early return.
    Result<AtomicFileWriter> Out = AtomicFileWriter::Begin(Path);
    if (!Out) {
        return std::unexpected(Out.error());
    }
    if (Result<void> Written = Out->Append(Header); !Written) {
        return Written;
    }
    const std::uint64_t Chunks = *CountedChunks;
    for (std::uint64_t I = 0; I < Chunks; ++I) {
        const std::size_t Begin = static_cast<std::size_t>(I * ChunkBytes);
        const std::size_t Length = std::min<std::size_t>(ChunkBytes, Plaintext.size() - std::min(Begin, Plaintext.size()));
        const auto Nonce = NonceFor(Prefix->data(), I);
        Result<std::vector<std::uint8_t>> Sealed =
            Cipher.Seal(Nonce, AadFor(Header, I, I + 1 == Chunks, CurrentVersion, BoundId), Plaintext.subspan(Begin, Length));
        if (!Sealed) {
            return std::unexpected(Sealed.error());
        }
        if (Result<void> Written = Out->Append(*Sealed); !Written) {
            return Written;
        }
    }
    return Out->Commit();
}

Result<std::shared_ptr<EncryptedByteSource>> EncryptedByteSource::Open(const std::filesystem::path& Path, std::shared_ptr<const AesGcm> Cipher,
                                                                       const std::string_view BoundId, const bool bAllowLegacyV1) {
    std::shared_ptr<EncryptedByteSource> Source(new EncryptedByteSource());
    Source->File.open(Path, std::ios::binary);
    if (!Source->File) {
        return MakeError(ErrorCode::NotFound, "cache file missing");
    }
    Source->Header.resize(EncryptedFile::HeaderBytes);
    Source->File.read(reinterpret_cast<char*>(Source->Header.data()), static_cast<std::streamsize>(Source->Header.size()));
    if (!Source->File || std::memcmp(Source->Header.data(), "YTMC", 4) != 0) {
        return MakeError(ErrorCode::CryptoError, "not a .ytmc file");
    }
    Source->Version = Source->Header[4];
    const bool bKnownVersion = Source->Version == EncryptedFile::CurrentVersion || (bAllowLegacyV1 && Source->Version == 1);
    if (!bKnownVersion) {
        return MakeError(ErrorCode::CryptoError, "unsupported .ytmc version");
    }
    if (Source->Version >= 2 && (BoundId.empty() || BoundId.size() > EncryptedFile::MaxBoundIdBytes)) {
        return MakeError(ErrorCode::InvalidArgument, "bound id missing or too long");
    }
    Source->BoundId = std::string(BoundId);
    Source->ChunkBytes = GetU32Le(Source->Header.data() + 8);
    Source->PlainSize = GetU64Le(Source->Header.data() + 12);
    if (Source->ChunkBytes < 4096 || Source->ChunkBytes > 16 * 1024 * 1024) {
        return MakeError(ErrorCode::CryptoError, "invalid chunk size");
    }
    const Result<std::uint64_t> Chunks = EncryptedFile::ChunkCount(Source->PlainSize, Source->ChunkBytes);
    if (!Chunks) {
        return MakeError(ErrorCode::CryptoError, "implausible plaintext size");
    }
    Source->ChunkCount = *Chunks;
    // Size check catches truncation/extension before any decrypt (the AAD catches the rest).
    const std::uint64_t Expected = EncryptedFile::HeaderBytes + Source->PlainSize + Source->ChunkCount * AesGcm::TagBytes;
    std::error_code Ec;
    if (std::filesystem::file_size(Path, Ec) != Expected) {
        return MakeError(ErrorCode::CryptoError, "cache file size mismatch (truncated or extended)");
    }
    Source->Cipher = std::move(Cipher);
    // Authenticate chunk 0 now: a wrong key, wrong id (swapped/renamed file) or tampered start
    // fails here, where the cache can drop the entry, instead of mid-playback.
    std::scoped_lock Lock(Source->Mutex);
    if (Result<const std::vector<std::uint8_t>*> First = Source->Chunk(0); !First) {
        return std::unexpected(First.error());
    }
    return Source;
}

Result<const std::vector<std::uint8_t>*> EncryptedByteSource::Chunk(const std::uint64_t Index) {
    if (const auto It = Decrypted.find(Index); It != Decrypted.end()) {
        // Least recently used: a hit moves to the back, so a chunk read again and again (the
        // header chunk) is not evicted first (it was first-in-first-out before).
        if (const auto At = std::find(Lru.begin(), Lru.end(), Index); At != Lru.end()) {
            Lru.erase(At);
            Lru.push_back(Index);
        }
        return &It->second;
    }
    const std::uint64_t PlainBegin = Index * ChunkBytes;
    const std::uint64_t PlainLength = std::min<std::uint64_t>(ChunkBytes, PlainSize - PlainBegin);
    std::vector<std::uint8_t> Sealed(static_cast<std::size_t>(PlainLength + AesGcm::TagBytes));
    File.clear();
    File.seekg(static_cast<std::streamoff>(EncryptedFile::HeaderBytes + Index * (static_cast<std::uint64_t>(ChunkBytes) + AesGcm::TagBytes)));
    File.read(reinterpret_cast<char*>(Sealed.data()), static_cast<std::streamsize>(Sealed.size()));
    if (!File) {
        return MakeError(ErrorCode::IoError, "cache read failed");
    }
    const auto Nonce = NonceFor(Header.data() + 20, Index);
    Result<std::vector<std::uint8_t>> Plain = Cipher->Open(Nonce, AadFor(Header, Index, Index + 1 == ChunkCount, Version, BoundId), Sealed);
    if (!Plain) {
        return std::unexpected(Plain.error());
    }
    if (Lru.size() >= 8) {
        Decrypted.erase(Lru.front());
        Lru.erase(Lru.begin());
    }
    Lru.push_back(Index);
    return &Decrypted.emplace(Index, std::move(*Plain)).first->second;
}

Result<std::size_t> EncryptedByteSource::ReadAt(const std::uint64_t Offset, const std::span<std::byte> Out) {
    std::scoped_lock Lock(Mutex);
    std::size_t Copied = 0;
    std::uint64_t Position = Offset;
    while (Copied < Out.size() && Position < PlainSize) {
        const std::uint64_t Index = Position / ChunkBytes;
        Result<const std::vector<std::uint8_t>*> Plain = Chunk(Index);
        if (!Plain) {
            return std::unexpected(Plain.error());
        }
        const std::uint64_t InChunk = Position - Index * ChunkBytes;
        const std::size_t N = static_cast<std::size_t>(std::min<std::uint64_t>((*Plain)->size() - InChunk, Out.size() - Copied));
        std::memcpy(Out.data() + Copied, (*Plain)->data() + InChunk, N);
        Copied += N;
        Position += N;
    }
    return Copied;
}

} // namespace unsignedhx
