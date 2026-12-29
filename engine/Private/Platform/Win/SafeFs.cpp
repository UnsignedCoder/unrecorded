#include "engine/Public/Core/SafeFs.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "engine/Private/Core/SafeFsDetail.h"
#include "engine/Public/Core/FsNoThrow.h"

// Windows half of SafeFs (ADR-0251): handles, reparse-point checks, rename and delete by handle.
// The trusted roots and the chain check are portable (Private/Core/SafeFs.cpp).

namespace unsignedhx {

using SafeFsDetail::CheckChain;
using SafeFsDetail::FindRoot;
using SafeFsDetail::IsBelowRoot;
using SafeFsDetail::Normalise;

namespace {
    /** UTF-8 text of a path for error messages (path::string() throws on unmappable characters). */
    constexpr auto ToUtf8 = &FsNoThrow::ToUtf8;

    /** The HANDLE inside a UniqueFileHandle. */
    HANDLE Native(const UniqueFileHandle& Handle) { return reinterpret_cast<HANDLE>(Handle.Get()); }

    /** Wraps a HANDLE (INVALID_HANDLE_VALUE becomes an empty UniqueFileHandle). */
    UniqueFileHandle Adopt(const HANDLE Raw, std::filesystem::path Path = {}) {
        return UniqueFileHandle(reinterpret_cast<UniqueFileHandle::NativeType>(Raw), std::move(Path));
    }

    /** Case-insensitive ordinal comparison, the way NTFS compares names. */
    bool SameText(const std::wstring& A, const std::wstring& B) {
        return CompareStringOrdinal(A.c_str(), static_cast<int>(A.size()), B.c_str(), static_cast<int>(B.size()), TRUE) == CSTR_EQUAL;
    }

    /** `\\?\C:\x` -> `C:\x`, `\\?\UNC\s\x` -> `\\s\x`. */
    std::wstring StripVerbatim(std::wstring Text) {
        if (Text.starts_with(L"\\\\?\\UNC\\")) {
            return L"\\\\" + Text.substr(8);
        }
        if (Text.starts_with(L"\\\\?\\")) {
            return Text.substr(4);
        }
        return Text;
    }

    /** The handle's normalised DOS path, or empty on failure. */
    std::wstring FinalPathOf(HANDLE Handle) {
        std::wstring Buffer(512, L'\0');
        for (int Attempt = 0; Attempt < 2; ++Attempt) {
            const DWORD Length = GetFinalPathNameByHandleW(Handle, Buffer.data(), static_cast<DWORD>(Buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            if (Length == 0) {
                return {};
            }
            if (Length < Buffer.size()) {
                Buffer.resize(Length);
                return StripVerbatim(std::move(Buffer));
            }
            Buffer.resize(static_cast<std::size_t>(Length) + 1);
        }
        return {};
    }

    /** Final path of a folder, following links (used for the trusted root and the no-root parent). */
    std::wstring FinalPathOfFolder(const std::filesystem::path& Folder) {
        const HANDLE Handle = CreateFileW(Folder.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                          FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Handle == INVALID_HANDLE_VALUE) {
            return {};
        }
        std::wstring Final = FinalPathOf(Handle);
        CloseHandle(Handle);
        return Final;
    }

    /** Attributes read from the handle itself (never re-resolves the name). */
    bool ReadTagInfo(HANDLE Handle, FILE_ATTRIBUTE_TAG_INFO& Out) {
        return GetFileInformationByHandleEx(Handle, FileAttributeTagInfo, &Out, sizeof(Out)) != 0;
    }

    /** Removes the name Path without following it: a link (file or folder kind) or a plain file. */
    bool UnlinkEntry(const std::filesystem::path& Path, const DWORD Attributes) {
        if ((Attributes & FILE_ATTRIBUTE_READONLY) != 0) {
            SetFileAttributesW(Path.c_str(), Attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
        }
        if ((Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return RemoveDirectoryW(Path.c_str()) != 0; // on a junction/dir symlink this removes the link only
        }
        return DeleteFileW(Path.c_str()) != 0; // on a file symlink or hard link this removes the name only
    }

    /** Marks an open handle for deletion (it must have DELETE access). */
    void DeleteByHandle(HANDLE Handle) {
        FILE_DISPOSITION_INFO Disposition{};
        Disposition.DeleteFile = TRUE;
        SetFileInformationByHandle(Handle, FileDispositionInfo, &Disposition, sizeof(Disposition));
    }

    /**
     * Opens an existing file or folder without following a reparse point at the leaf.
     * Access and ShareMode are Win32 masks (DELETE is needed to rename through the handle);
     * bDirectory adds FILE_FLAG_BACKUP_SEMANTICS and must match what exists.
     * Returns the verified handle; NotFound when missing; InvalidState when it is a link.
     */
    Result<UniqueFileHandle> OpenNoFollow(const std::filesystem::path& Path, const DWORD Access, const DWORD ShareMode, const bool bDirectory) {
        // Folders above the leaf by name; the leaf itself by handle below (no gap for a swap there).
        if (Result<void> Links = CheckChain(Normalise(Path), false); !Links) {
            return std::unexpected(Links.error());
        }
        const DWORD Flags = FILE_FLAG_OPEN_REPARSE_POINT | (bDirectory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
        UniqueFileHandle Handle;
        if (const HANDLE Raw = CreateFileW(Path.c_str(), Access, ShareMode, nullptr, OPEN_EXISTING, Flags, nullptr); Raw != INVALID_HANDLE_VALUE) {
            Handle = Adopt(Raw, Normalise(Path));
        } else {
            const DWORD Error = GetLastError();
            const ErrorCode Code = Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND ? ErrorCode::NotFound : ErrorCode::IoError;
            return MakeError(Code, std::format("cannot open {} (error {})", ToUtf8(Path), Error));
        }
        FILE_ATTRIBUTE_TAG_INFO Tag{};
        if (!ReadTagInfo(Native(Handle), Tag)) {
            return MakeError(ErrorCode::IoError, std::format("cannot read attributes of {} (error {})", ToUtf8(Path), GetLastError()));
        }
        if ((Tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(Path));
        }
        if (((Tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != bDirectory) {
            return MakeError(ErrorCode::InvalidState, ToUtf8(Path) + (bDirectory ? " is not a folder" : " is a folder"));
        }
        if (Result<void> Verified = SafeFs::VerifyHandlePath(Handle, Path); !Verified) {
            return std::unexpected(Verified.error());
        }
        return Handle;
    }

    /**
     * Opens a destination folder and holds it without FILE_SHARE_DELETE, so neither it nor an
     * ancestor can be renamed or swapped for a junction while a rename into it runs. Inside a root
     * the folder must be link-free and verified; a root itself or an untracked folder is trusted.
     */
    Result<UniqueFileHandle> OpenFolderPinned(const std::filesystem::path& Normal) {
        constexpr DWORD Share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        if (IsBelowRoot(Normal)) {
            return OpenNoFollow(Normal, FILE_READ_ATTRIBUTES, Share, true);
        }
        const HANDLE Raw = CreateFileW(Normal.c_str(), FILE_READ_ATTRIBUTES, Share, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Raw == INVALID_HANDLE_VALUE) {
            return MakeError(ErrorCode::IoError, std::format("cannot open the folder {} (error {})", ToUtf8(Normal), GetLastError()));
        }
        return Adopt(Raw, Normal);
    }
} // namespace

namespace SafeFsDetail {
    bool SameName(const std::filesystem::path& A, const std::filesystem::path& B) { return SameText(A.native(), B.native()); }

    void CloseNative(const UniqueFileHandle::NativeType Handle) noexcept { CloseHandle(reinterpret_cast<HANDLE>(Handle)); }
} // namespace SafeFsDetail

// --- SafeFs (Windows) ---

bool SafeFs::IsReparsePoint(const std::filesystem::path& Path) {
    const DWORD Attributes = GetFileAttributesW(Path.c_str());
    return Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

Result<void> SafeFs::VerifyHandlePath(const UniqueFileHandle& Handle, const std::filesystem::path& Expected) {
    const std::wstring Final = FinalPathOf(Native(Handle));
    if (Final.empty()) {
        return MakeError(ErrorCode::IoError, std::format("cannot read the final path of a handle (error {})", GetLastError()));
    }
    const std::filesystem::path Normal = Normalise(Expected);
    const std::filesystem::path Root = FindRoot(Normal);
    std::filesystem::path ExpectedFinal;
    if (!Root.empty()) {
        const std::wstring RootFinal = FinalPathOfFolder(Root);
        if (RootFinal.empty()) {
            return MakeError(ErrorCode::IoError, "cannot resolve the trusted root " + ToUtf8(Root));
        }
        const std::filesystem::path Tail = Normal.lexically_relative(Root);
        ExpectedFinal = Tail.empty() || Tail == "." ? std::filesystem::path(RootFinal) : std::filesystem::path(RootFinal) / Tail;
    } else {
        // No root: everything above the leaf is trusted, so compare against the parent as Windows resolves it.
        const std::wstring ParentFinal = FinalPathOfFolder(Normal.parent_path());
        if (ParentFinal.empty()) {
            return MakeError(ErrorCode::IoError, "cannot resolve the folder of " + ToUtf8(Normal));
        }
        ExpectedFinal = std::filesystem::path(ParentFinal) / Normal.filename();
    }
    if (!SameText(ExpectedFinal.lexically_normal().wstring(), std::filesystem::path(Final).lexically_normal().wstring())) {
        return MakeError(ErrorCode::InvalidState, "path " + ToUtf8(Normal) + " resolved to " + ToUtf8(std::filesystem::path(Final)) + " (a junction or symlink)");
    }
    return {};
}

Result<UniqueFileHandle> SafeFs::CreateNewFile(const std::filesystem::path& Target, const FileAccess Access) {
    // The folders first: unlinking a name through a junctioned folder would delete a file elsewhere.
    if (Result<void> Links = CheckChain(Normalise(Target), false); !Links) {
        return std::unexpected(Links.error());
    }
    if (const DWORD Attributes = GetFileAttributesW(Target.c_str()); Attributes != INVALID_FILE_ATTRIBUTES) {
        const bool bRealFolder = (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
        if (bRealFolder) {
            return MakeError(ErrorCode::InvalidState, "a folder is in the way of " + ToUtf8(Target));
        }
        if (!UnlinkEntry(Target, Attributes)) {
            return MakeError(ErrorCode::IoError, std::format("cannot remove the old {} (error {})", ToUtf8(Target), GetLastError()));
        }
    }
    // WriteExclusive: no sharing, so nothing else may read a half-written temp file. AppendShared
    // (the live log): share read so the user and the diagnostics bundle can open it, share write so
    // the re-open below can take over the file object.
    const bool bAppend = Access == FileAccess::AppendShared;
    const DWORD Desired = bAppend ? (FILE_APPEND_DATA | SYNCHRONIZE) : GENERIC_WRITE;
    const DWORD Share = bAppend ? (FILE_SHARE_READ | FILE_SHARE_WRITE) : 0;
    // CREATE_NEW + OPEN_REPARSE_POINT: anything that reappeared at the name (a raced-in link) makes this fail.
    // The handle always includes DELETE so a failed verification deletes exactly this file.
    const HANDLE Raw = CreateFileW(Target.c_str(), Desired | DELETE, Share, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (Raw == INVALID_HANDLE_VALUE) {
        return MakeError(ErrorCode::IoError, std::format("cannot create {} (error {})", ToUtf8(Target), GetLastError()));
    }
    UniqueFileHandle Handle = Adopt(Raw, Normalise(Target));
    if (Result<void> Verified = VerifyHandlePath(Handle, Target); !Verified) {
        DeleteByHandle(Raw); // delete exactly the file we created, wherever it landed
        return std::unexpected(Verified.error());
    }
    if (!bAppend) {
        return Handle;
    }
    // Re-open the verified file object without DELETE access: readers that don't share delete
    // (the CRT's fopen, the diagnostics bundle) must still be able to open the live log.
    const HANDLE Reopened = ReOpenFile(Raw, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (Reopened == INVALID_HANDLE_VALUE) {
        return MakeError(ErrorCode::IoError, std::format("cannot re-open {} (error {})", ToUtf8(Target), GetLastError()));
    }
    return Adopt(Reopened, Handle.GetPath());
}

Result<void> SafeFs::WriteAll(const UniqueFileHandle& Handle, std::span<const std::uint8_t> Bytes) {
    if (!Handle) {
        return MakeError(ErrorCode::InvalidState, "write to a closed file");
    }
    while (!Bytes.empty()) {
        const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Bytes.size(), 1u << 30));
        DWORD Written = 0;
        if (!WriteFile(Native(Handle), Bytes.data(), Chunk, &Written, nullptr) || Written == 0) {
            return MakeError(ErrorCode::IoError, std::format("file write failed (error {})", GetLastError()));
        }
        Bytes = Bytes.subspan(Written);
    }
    return {};
}

Result<void> SafeFs::Flush(const UniqueFileHandle& Handle) {
    if (!Handle || !FlushFileBuffers(Native(Handle))) {
        return MakeError(ErrorCode::IoError, std::format("file flush failed (error {})", GetLastError()));
    }
    return {};
}

void SafeFs::DeleteOpenFile(const UniqueFileHandle& Handle) {
    if (Handle) {
        DeleteByHandle(Native(Handle)); // exactly this file, never a name
    }
}

Result<void> SafeFs::RenameHandle(const UniqueFileHandle& Handle, const std::filesystem::path& To, const bool bReplace) {
    const std::filesystem::path Destination = Normalise(To);
    if (Result<void> Links = CheckChain(Destination, false); !Links) {
        return Links;
    }
    if (bReplace) {
        if (const DWORD Attributes = GetFileAttributesW(Destination.c_str());
            Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && !UnlinkEntry(Destination, Attributes)) {
            return MakeError(ErrorCode::IoError, std::format("cannot remove the link at {} (error {})", ToUtf8(Destination), GetLastError()));
        }
    }
    // Pin the destination folder: without FILE_SHARE_DELETE nobody can rename it (or an ancestor
    // with it inside) or swap it for a junction until the rename is done.
    Result<UniqueFileHandle> Folder = OpenFolderPinned(Destination.parent_path());
    if (!Folder) {
        return std::unexpected(Folder.error());
    }

    const std::wstring Name = Destination.wstring();
    const std::size_t NameBytes = Name.size() * sizeof(wchar_t);
    std::vector<std::byte> Buffer(sizeof(FILE_RENAME_INFO) + NameBytes);
    auto* Info = reinterpret_cast<FILE_RENAME_INFO*>(Buffer.data());
    Info->ReplaceIfExists = bReplace ? TRUE : FALSE;
    Info->RootDirectory = nullptr;
    Info->FileNameLength = static_cast<DWORD>(NameBytes);
    std::memcpy(Info->FileName, Name.data(), NameBytes);
    if (!SetFileInformationByHandle(Native(Handle), FileRenameInfo, Info, static_cast<DWORD>(Buffer.size()))) {
        const DWORD Error = GetLastError();
        const ErrorCode Code = Error == ERROR_ALREADY_EXISTS || Error == ERROR_FILE_EXISTS ? ErrorCode::InvalidState : ErrorCode::IoError;
        return MakeError(Code, std::format("cannot rename to {} (error {})", ToUtf8(Destination), Error));
    }
    // The equivalent of MOVEFILE_WRITE_THROUGH: flush so the rename's metadata is durable too
    // (fails harmlessly on a folder or a handle without write access).
    FlushFileBuffers(Native(Handle));
    return {};
}

Result<void> SafeFs::Rename(const std::filesystem::path& From, const std::filesystem::path& To, const bool bReplace) {
    const DWORD Attributes = GetFileAttributesW(From.c_str());
    if (Attributes == INVALID_FILE_ATTRIBUTES) {
        return MakeError(ErrorCode::NotFound, "nothing to rename at " + ToUtf8(From));
    }
    const bool bDirectory = (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    Result<UniqueFileHandle> Source = OpenNoFollow(From, DELETE | SYNCHRONIZE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, bDirectory);
    if (!Source) {
        return std::unexpected(Source.error());
    }
    return RenameHandle(*Source, To, bReplace);
}

Result<void> SafeFs::RemoveTree(const std::filesystem::path& Dir) {
    const DWORD Attributes = GetFileAttributesW(Dir.c_str());
    if (Attributes == INVALID_FILE_ATTRIBUTES) {
        return {};
    }
    if ((Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || (Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return UnlinkEntry(Dir, Attributes) ? Result<void>{} : MakeError(ErrorCode::IoError, std::format("cannot delete {} (error {})", ToUtf8(Dir), GetLastError()));
    }
    bool bAllRemoved = true;
    // FindFirstFileExW reports each entry's own attributes (links are never resolved).
    WIN32_FIND_DATAW Data{};
    const std::wstring Pattern = (Dir / L"*").wstring();
    if (const HANDLE Find = FindFirstFileExW(Pattern.c_str(), FindExInfoBasic, &Data, FindExSearchNameMatch, nullptr, 0); Find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring_view Name = Data.cFileName;
            if (Name == L"." || Name == L"..") {
                continue;
            }
            const std::filesystem::path Child = Dir / Name;
            const bool bPlainFolder = (Data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (Data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
            if (bPlainFolder) {
                bAllRemoved = RemoveTree(Child).has_value() && bAllRemoved;
            } else {
                bAllRemoved = UnlinkEntry(Child, Data.dwFileAttributes) && bAllRemoved;
            }
        } while (FindNextFileW(Find, &Data));
        FindClose(Find);
    }
    if (!RemoveDirectoryW(Dir.c_str()) || !bAllRemoved) {
        return MakeError(ErrorCode::IoError, "could not delete everything under " + ToUtf8(Dir));
    }
    return {};
}

} // namespace unsignedhx
