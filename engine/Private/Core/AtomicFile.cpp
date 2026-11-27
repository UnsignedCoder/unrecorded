#include "engine/Public/Core/AtomicFile.h"

#include <algorithm>
#include <format>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "engine/Public/Core/SafeFs.h"

namespace unsignedhx {

Result<AtomicFileWriter> AtomicFileWriter::Begin(const std::filesystem::path& Target) {
    AtomicFileWriter Writer;
    Writer.Target = Target;
    Writer.Temp = Target;
    Writer.Temp += ".tmp";
    // The target itself (or a folder below its data root) must not be a link (M0-10).
    if (Result<void> Links = SafeFs::RefuseLinks(Target); !Links) {
        return std::unexpected(Links.error());
    }
    // No sharing: nothing else may read a half-written temp file. CreateNewFile unlinks a planted
    // `.tmp` link or hard link instead of writing through it, and verifies where the file landed.
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Writer.Temp, GENERIC_WRITE, 0);
    if (!File) {
        return std::unexpected(File.error());
    }
    Writer.Handle = File->Release();
    return Writer;
}

AtomicFileWriter::AtomicFileWriter(AtomicFileWriter&& Other) noexcept
    : Target(std::move(Other.Target)), Temp(std::move(Other.Temp)), Handle(std::exchange(Other.Handle, nullptr)),
      bCommitted(std::exchange(Other.bCommitted, true)) {}

AtomicFileWriter& AtomicFileWriter::operator=(AtomicFileWriter&& Other) noexcept {
    if (this != &Other) {
        Discard();
        Target = std::move(Other.Target);
        Temp = std::move(Other.Temp);
        Handle = std::exchange(Other.Handle, nullptr);
        bCommitted = std::exchange(Other.bCommitted, true);
    }
    return *this;
}

AtomicFileWriter::~AtomicFileWriter() { Discard(); }

void AtomicFileWriter::Discard() noexcept {
    if (Handle) {
        if (!bCommitted) {
            // Delete through the handle (opened with DELETE): exactly our temp file, never a name.
            FILE_DISPOSITION_INFO Disposition{};
            Disposition.DeleteFile = TRUE;
            SetFileInformationByHandle(static_cast<HANDLE>(Handle), FileDispositionInfo, &Disposition, sizeof(Disposition));
        }
        CloseHandle(static_cast<HANDLE>(Handle));
        Handle = nullptr;
    }
    bCommitted = true;
}

Result<void> AtomicFileWriter::Append(std::span<const std::uint8_t> Bytes) {
    if (!Handle) {
        return MakeError(ErrorCode::InvalidState, "atomic writer already closed");
    }
    while (!Bytes.empty()) {
        const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Bytes.size(), 1u << 30));
        DWORD Written = 0;
        if (!WriteFile(static_cast<HANDLE>(Handle), Bytes.data(), Chunk, &Written, nullptr) || Written == 0) {
            return MakeError(ErrorCode::IoError, std::format("temp file write failed (error {})", GetLastError()));
        }
        Bytes = Bytes.subspan(Written);
    }
    return {};
}

Result<void> AtomicFileWriter::Commit() {
    if (!Handle) {
        return MakeError(ErrorCode::InvalidState, "atomic writer already closed");
    }
    // Data must be on disk before the rename is, or a power cut could expose an empty file.
    if (!FlushFileBuffers(static_cast<HANDLE>(Handle))) {
        return MakeError(ErrorCode::IoError, "temp file flush failed");
    }
    // Rename through the handle we still hold exclusively: nobody can swap the temp file between
    // the flush and the rename, and the destination folder is pinned and verified (M0-10).
    if (Result<void> Renamed = SafeFs::RenameHandle(Handle, Target, true); !Renamed) {
        return MakeError(ErrorCode::IoError, "atomic replace failed: " + Renamed.error().Message);
    }
    bCommitted = true;
    // The equivalent of MOVEFILE_WRITE_THROUGH: flush again so the rename's metadata is durable too.
    FlushFileBuffers(static_cast<HANDLE>(Handle));
    CloseHandle(static_cast<HANDLE>(Handle));
    Handle = nullptr;
    return {};
}

Result<void> WriteFileAtomic(const std::filesystem::path& Target, const std::span<const std::uint8_t> Bytes) {
    Result<AtomicFileWriter> Writer = AtomicFileWriter::Begin(Target);
    if (!Writer) {
        return std::unexpected(Writer.error());
    }
    if (Result<void> Written = Writer->Append(Bytes); !Written) {
        return Written;
    }
    return Writer->Commit();
}

} // namespace unsignedhx
