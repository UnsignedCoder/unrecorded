#include "engine/Public/Core/AtomicFile.h"

#include <utility>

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
    Result<UniqueFileHandle> File = SafeFs::CreateNewFile(Writer.Temp, FileAccess::WriteExclusive);
    if (!File) {
        return std::unexpected(File.error());
    }
    Writer.File = std::move(*File);
    return Writer;
}

AtomicFileWriter::AtomicFileWriter(AtomicFileWriter&& Other) noexcept
    : Target(std::move(Other.Target)), Temp(std::move(Other.Temp)), File(std::move(Other.File)), bCommitted(std::exchange(Other.bCommitted, true)) {}

AtomicFileWriter& AtomicFileWriter::operator=(AtomicFileWriter&& Other) noexcept {
    if (this != &Other) {
        Discard();
        Target = std::move(Other.Target);
        Temp = std::move(Other.Temp);
        File = std::move(Other.File);
        bCommitted = std::exchange(Other.bCommitted, true);
    }
    return *this;
}

AtomicFileWriter::~AtomicFileWriter() { Discard(); }

void AtomicFileWriter::Discard() noexcept {
    if (File) {
        if (!bCommitted) {
            // Exactly our temp file (by handle, or by a name that still refers to it), never a name alone.
            SafeFs::DeleteOpenFile(File);
        }
        File.Reset();
    }
    bCommitted = true;
}

Result<void> AtomicFileWriter::Append(const std::span<const std::uint8_t> Bytes) {
    if (!File) {
        return MakeError(ErrorCode::InvalidState, "atomic writer already closed");
    }
    if (Result<void> Written = SafeFs::WriteAll(File, Bytes); !Written) {
        return MakeError(ErrorCode::IoError, "temp file write failed: " + Written.error().Message);
    }
    return {};
}

Result<void> AtomicFileWriter::Commit() {
    if (!File) {
        return MakeError(ErrorCode::InvalidState, "atomic writer already closed");
    }
    // Data must be on disk before the rename is, or a power cut could expose an empty file.
    if (Result<void> Flushed = SafeFs::Flush(File); !Flushed) {
        return MakeError(ErrorCode::IoError, "temp file flush failed");
    }
    // Rename through the handle we still hold exclusively: nobody can swap the temp file between
    // the flush and the rename, and the destination folder is pinned and verified (M0-10). The
    // rename's own metadata is made durable inside RenameHandle.
    if (Result<void> Renamed = SafeFs::RenameHandle(File, Target, true); !Renamed) {
        return MakeError(ErrorCode::IoError, "atomic replace failed: " + Renamed.error().Message);
    }
    bCommitted = true;
    File.Reset();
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
