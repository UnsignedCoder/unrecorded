#include "engine/Public/Core/SafeFs.h"

#include <cstring>
#include <format>
#include <mutex>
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

namespace unsignedhx {

namespace {
    /** Guards TrustedRoots. */
    std::mutex RootsMutex;
    /** Registered roots, lexically normalised. */
    std::vector<std::filesystem::path> TrustedRoots;

    /** UTF-8 text of a path for error messages (path::string() throws on unmappable characters). */
    std::string ToUtf8(const std::filesystem::path& Path) {
        const std::u8string Text = Path.u8string();
        return std::string(Text.begin(), Text.end());
    }

    /** Absolute, lexically normal form without a trailing separator. */
    std::filesystem::path Normalise(const std::filesystem::path& Path) {
        std::error_code Ec;
        std::filesystem::path Absolute = std::filesystem::absolute(Path, Ec);
        if (Ec) {
            Absolute = Path;
        }
        std::filesystem::path Normal = Absolute.lexically_normal();
        if (!Normal.has_filename() && Normal.has_relative_path()) {
            Normal = Normal.parent_path();
        }
        return Normal;
    }

    /** Case-insensitive ordinal comparison, the way NTFS compares names. */
    bool SameText(const std::wstring& A, const std::wstring& B) {
        return CompareStringOrdinal(A.c_str(), static_cast<int>(A.size()), B.c_str(), static_cast<int>(B.size()), TRUE) == CSTR_EQUAL;
    }

    /** True if Root is Path or one of its ancestors (component-wise, case-insensitive). */
    bool IsUnder(const std::filesystem::path& Path, const std::filesystem::path& Root) {
        auto P = Path.begin();
        for (auto R = Root.begin(); R != Root.end(); ++R, ++P) {
            if (P == Path.end() || !SameText(P->wstring(), R->wstring())) {
                return false;
            }
        }
        return true;
    }

    /** The longest registered root containing Path, or empty. */
    std::filesystem::path FindRoot(const std::filesystem::path& Normal) {
        std::scoped_lock Lock(RootsMutex);
        std::filesystem::path Best;
        for (const std::filesystem::path& Root : TrustedRoots) {
            if (IsUnder(Normal, Root) && std::distance(Root.begin(), Root.end()) > std::distance(Best.begin(), Best.end())) {
                Best = Root;
            }
        }
        return Best;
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

    /** True if Normal lies strictly inside a registered root (the root itself and anything outside are trusted). */
    bool IsBelowRoot(const std::filesystem::path& Normal) {
        const std::filesystem::path Root = FindRoot(Normal);
        return !Root.empty() && !SameText(Normal.wstring(), Root.wstring());
    }

    /**
     * Refuses a reparse point among the components strictly between Normal and its root, plus
     * Normal itself when bIncludeLeaf. Without a root covering Normal only the leaf can count.
     */
    Result<void> CheckChain(const std::filesystem::path& Normal, const bool bIncludeLeaf) {
        const std::filesystem::path Root = FindRoot(Normal);
        if (Root.empty()) {
            if (bIncludeLeaf && SafeFs::IsReparsePoint(Normal)) {
                return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(Normal));
            }
            return {};
        }
        std::filesystem::path Current = bIncludeLeaf ? Normal : Normal.parent_path();
        // Walk up to (not including) the root; stop if the walk ever leaves it.
        while (IsUnder(Current, Root) && !SameText(Current.wstring(), Root.wstring())) {
            if (SafeFs::IsReparsePoint(Current)) {
                return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(Current));
            }
            Current = Current.parent_path();
        }
        return {};
    }

    /**
     * Opens a destination folder and holds it without FILE_SHARE_DELETE, so neither it nor an
     * ancestor can be renamed or swapped for a junction while a rename into it runs. Inside a root
     * the folder must be link-free and verified; a root itself or an untracked folder is trusted.
     */
    Result<UniqueFileHandle> OpenFolderPinned(const std::filesystem::path& Normal) {
        constexpr DWORD Share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        if (IsBelowRoot(Normal)) {
            return SafeFs::OpenNoFollow(Normal, FILE_READ_ATTRIBUTES, Share, true);
        }
        const HANDLE Raw = CreateFileW(Normal.c_str(), FILE_READ_ATTRIBUTES, Share, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Raw == INVALID_HANDLE_VALUE) {
            return MakeError(ErrorCode::IoError, std::format("cannot open the folder {} (error {})", ToUtf8(Normal), GetLastError()));
        }
        return UniqueFileHandle(Raw);
    }

    /** Marks an open handle for deletion (it must have DELETE access). */
    void DeleteByHandle(HANDLE Handle) {
        FILE_DISPOSITION_INFO Disposition{};
        Disposition.DeleteFile = TRUE;
        SetFileInformationByHandle(Handle, FileDispositionInfo, &Disposition, sizeof(Disposition));
    }
} // namespace

// --- UniqueFileHandle ---

UniqueFileHandle::UniqueFileHandle(UniqueFileHandle&& Other) noexcept : Handle(std::exchange(Other.Handle, nullptr)) {}

UniqueFileHandle& UniqueFileHandle::operator=(UniqueFileHandle&& Other) noexcept {
    if (this != &Other) {
        Reset();
        Handle = std::exchange(Other.Handle, nullptr);
    }
    return *this;
}

UniqueFileHandle::~UniqueFileHandle() { Reset(); }

void* UniqueFileHandle::Release() { return std::exchange(Handle, nullptr); }

void UniqueFileHandle::Reset() {
    if (Handle) {
        CloseHandle(static_cast<HANDLE>(Handle));
        Handle = nullptr;
    }
}

// --- SafeFs ---

void SafeFs::AddTrustedRoot(const std::filesystem::path& Root) {
    const std::filesystem::path Normal = Normalise(Root);
    std::scoped_lock Lock(RootsMutex);
    for (const std::filesystem::path& Existing : TrustedRoots) {
        if (SameText(Existing.wstring(), Normal.wstring())) {
            return;
        }
    }
    TrustedRoots.push_back(Normal);
}

void SafeFs::ClearTrustedRoots() {
    std::scoped_lock Lock(RootsMutex);
    TrustedRoots.clear();
}

bool SafeFs::IsReparsePoint(const std::filesystem::path& Path) {
    const DWORD Attributes = GetFileAttributesW(Path.c_str());
    return Attributes != INVALID_FILE_ATTRIBUTES && (Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

Result<void> SafeFs::RefuseLinks(const std::filesystem::path& Target) { return CheckChain(Normalise(Target), true); }

Result<void> SafeFs::VerifyHandlePath(void* Handle, const std::filesystem::path& Expected) {
    const std::wstring Final = FinalPathOf(static_cast<HANDLE>(Handle));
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

Result<UniqueFileHandle> SafeFs::OpenNoFollow(const std::filesystem::path& Path, const std::uint32_t Access, const std::uint32_t ShareMode,
                                              const bool bDirectory) {
    // Folders above the leaf by name; the leaf itself by handle below (no gap for a swap there).
    if (Result<void> Links = CheckChain(Normalise(Path), false); !Links) {
        return std::unexpected(Links.error());
    }
    const DWORD Flags = FILE_FLAG_OPEN_REPARSE_POINT | (bDirectory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    UniqueFileHandle Handle;
    if (const HANDLE Raw = CreateFileW(Path.c_str(), Access, ShareMode, nullptr, OPEN_EXISTING, Flags, nullptr); Raw != INVALID_HANDLE_VALUE) {
        Handle = UniqueFileHandle(Raw);
    } else {
        const DWORD Error = GetLastError();
        const ErrorCode Code = Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND ? ErrorCode::NotFound : ErrorCode::IoError;
        return MakeError(Code, std::format("cannot open {} (error {})", ToUtf8(Path), Error));
    }
    FILE_ATTRIBUTE_TAG_INFO Tag{};
    if (!ReadTagInfo(static_cast<HANDLE>(Handle.Get()), Tag)) {
        return MakeError(ErrorCode::IoError, std::format("cannot read attributes of {} (error {})", ToUtf8(Path), GetLastError()));
    }
    if ((Tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(Path));
    }
    if (((Tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != bDirectory) {
        return MakeError(ErrorCode::InvalidState, ToUtf8(Path) + (bDirectory ? " is not a folder" : " is a folder"));
    }
    if (Result<void> Verified = VerifyHandlePath(Handle.Get(), Path); !Verified) {
        return std::unexpected(Verified.error());
    }
    return Handle;
}

Result<UniqueFileHandle> SafeFs::CreateNewFile(const std::filesystem::path& Target, const std::uint32_t Access, const std::uint32_t ShareMode) {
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
    // CREATE_NEW + OPEN_REPARSE_POINT: anything that reappeared at the name (a raced-in link) makes this fail.
    const HANDLE Raw = CreateFileW(Target.c_str(), Access | DELETE, ShareMode, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (Raw == INVALID_HANDLE_VALUE) {
        return MakeError(ErrorCode::IoError, std::format("cannot create {} (error {})", ToUtf8(Target), GetLastError()));
    }
    UniqueFileHandle Handle(Raw);
    if (Result<void> Verified = VerifyHandlePath(Raw, Target); !Verified) {
        DeleteByHandle(Raw); // delete exactly the file we created, wherever it landed
        return std::unexpected(Verified.error());
    }
    return Handle;
}

Result<void> SafeFs::RenameHandle(void* Handle, const std::filesystem::path& To, const bool bReplace) {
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
    if (!SetFileInformationByHandle(static_cast<HANDLE>(Handle), FileRenameInfo, Info, static_cast<DWORD>(Buffer.size()))) {
        const DWORD Error = GetLastError();
        const ErrorCode Code = Error == ERROR_ALREADY_EXISTS || Error == ERROR_FILE_EXISTS ? ErrorCode::InvalidState : ErrorCode::IoError;
        return MakeError(Code, std::format("cannot rename to {} (error {})", ToUtf8(Destination), Error));
    }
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
    return RenameHandle(Source->Get(), To, bReplace);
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
