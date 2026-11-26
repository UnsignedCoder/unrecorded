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

namespace unsignedhx {

Result<AtomicFileWriter> AtomicFileWriter::Begin(const std::filesystem::path& Target) {
    AtomicFileWriter Writer;
    Writer.Target = Target;
    Writer.Temp = Target;
    Writer.Temp += ".tmp";
    // No sharing: nothing else may read a half-written temp file.
    HANDLE File = CreateFileW(Writer.Temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        return MakeError(ErrorCode::IoError, std::format("cannot create temp file (error {})", GetLastError()));
    }
    Writer.Handle = File;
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
        CloseHandle(static_cast<HANDLE>(Handle));
        Handle = nullptr;
    }
    if (!bCommitted && !Temp.empty()) {
        DeleteFileW(Temp.c_str());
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
    const bool bFlushed = FlushFileBuffers(static_cast<HANDLE>(Handle)) != 0;
    CloseHandle(static_cast<HANDLE>(Handle));
    Handle = nullptr;
    if (!bFlushed) {
        return MakeError(ErrorCode::IoError, "temp file flush failed");
    }
    if (!MoveFileExW(Temp.c_str(), Target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return MakeError(ErrorCode::IoError, std::format("atomic replace failed (error {})", GetLastError()));
    }
    bCommitted = true;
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
