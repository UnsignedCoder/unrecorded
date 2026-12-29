#include "engine/Public/Core/SafeFs.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <string>
#include <system_error>
#include <utility>

#include "engine/Private/Core/SafeFsDetail.h"
#include "engine/Public/Core/FsNoThrow.h"

// POSIX half of SafeFs (ADR-0251, ANDROID_PORTABILITY.md "Core/AtomicFile, SafeFs"). Used by the
// Android build and any later Linux or macOS port. The rules are the Windows ones (SafeFs.h) with
// POSIX means: every folder below a trusted root is opened one component at a time with `openat`
// and `O_NOFOLLOW | O_DIRECTORY` from the root's descriptor, so a component swapped for a symlink
// makes the walk fail instead of being followed; files are created with `O_EXCL | O_NOFOLLOW`;
// a rename or delete by name first checks (device, inode) that the name is still the open file.

namespace unsignedhx {

using SafeFsDetail::FindRoot;
using SafeFsDetail::Normalise;

namespace {
    /** UTF-8 text of a path for error messages. */
    constexpr auto ToUtf8 = &FsNoThrow::ToUtf8;

    /** The text of an errno value. */
    std::string ErrnoText(const int Error) { return std::generic_category().message(Error); }

    /** An error built from errno. */
    Error ErrnoError(const ErrorCode Code, const std::string& What, const int Number) {
        return Error{.Code = Code, .Message = What + " (" + ErrnoText(Number) + ")"};
    }

    /** The descriptor inside a UniqueFileHandle. */
    int Fd(const UniqueFileHandle& Handle) { return static_cast<int>(Handle.Get()); }

    /** Owns a folder descriptor. */
    class DirFd {
    public:
        DirFd() = default;
        explicit DirFd(const int InFd) : Value(InFd) {}
        DirFd(DirFd&& Other) noexcept : Value(std::exchange(Other.Value, -1)) {}
        DirFd& operator=(DirFd&& Other) noexcept {
            if (this != &Other) {
                Close();
                Value = std::exchange(Other.Value, -1);
            }
            return *this;
        }
        DirFd(const DirFd&) = delete;
        DirFd& operator=(const DirFd&) = delete;
        ~DirFd() { Close(); }

        /** The descriptor (still owned). */
        int Get() const { return Value; }

    private:
        void Close() {
            if (Value >= 0) {
                ::close(Value);
                Value = -1;
            }
        }
        /** The owned descriptor, or -1. */
        int Value = -1;
    };

    /** open(2)/openat(2) retried on EINTR. */
    int OpenAt(const int Dir, const char* Name, const int Flags, const mode_t Mode = 0) {
        int Result = -1;
        do {
            Result = ::openat(Dir, Name, Flags, Mode);
        } while (Result < 0 && errno == EINTR);
        return Result;
    }

    /**
     * Opens Folder (normalised) for *at() calls. Below a trusted root every component is opened
     * with O_NOFOLLOW from the root's descriptor, so the result is the real folder at that place;
     * the root itself, and a folder outside every root, are opened normally (trusted).
     */
    Result<DirFd> OpenFolder(const std::filesystem::path& Folder) {
        const std::filesystem::path Root = FindRoot(Folder);
        const std::filesystem::path Start = Root.empty() ? Folder : Root;
        DirFd Current(OpenAt(AT_FDCWD, Start.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (Current.Get() < 0) {
            const int Number = errno;
            return std::unexpected(ErrnoError(Number == ENOENT ? ErrorCode::NotFound : ErrorCode::IoError, "cannot open the folder " + ToUtf8(Start), Number));
        }
        if (Root.empty()) {
            return Current;
        }
        const std::filesystem::path Tail = Folder.lexically_relative(Root);
        if (Tail.empty() || Tail == ".") {
            return Current;
        }
        std::filesystem::path Walked = Root;
        for (const std::filesystem::path& Component : Tail) {
            Walked /= Component;
            DirFd Next(OpenAt(Current.Get(), Component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (Next.Get() < 0) {
                const int Number = errno;
                if (Number == ELOOP || Number == ENOTDIR) {
                    return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(Walked));
                }
                return std::unexpected(ErrnoError(Number == ENOENT ? ErrorCode::NotFound : ErrorCode::IoError, "cannot open the folder " + ToUtf8(Walked), Number));
            }
            Current = std::move(Next);
        }
        return Current;
    }

    /** lstat of Name inside Dir (never follows). */
    bool StatAt(const int Dir, const std::filesystem::path& Name, struct stat& Out) { return ::fstatat(Dir, Name.c_str(), &Out, AT_SYMLINK_NOFOLLOW) == 0; }

    /** True if Name inside Dir is the file open as Handle (same device and inode). */
    bool NameIsHandle(const int Dir, const std::filesystem::path& Name, const int Handle) {
        struct stat ByName {};
        struct stat ByHandle {};
        return StatAt(Dir, Name, ByName) && ::fstat(Handle, &ByHandle) == 0 && ByName.st_dev == ByHandle.st_dev && ByName.st_ino == ByHandle.st_ino;
    }

    /** Deletes Name inside Parent and everything below it, never descending through a symlink. */
    bool RemoveTreeAt(const int Parent, const char* Name) {
        const int Raw = OpenAt(Parent, Name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (Raw < 0) {
            // A symlink (ELOOP) or a file (ENOTDIR): remove the name only.
            return errno == ENOENT || ::unlinkat(Parent, Name, 0) == 0 || errno == ENOENT;
        }
        DIR* Listing = ::fdopendir(Raw);
        if (!Listing) {
            ::close(Raw);
            return false;
        }
        bool bAllRemoved = true;
        while (const dirent* Entry = ::readdir(Listing)) {
            const std::string_view Child = Entry->d_name;
            if (Child == "." || Child == "..") {
                continue;
            }
            struct stat Info {};
            if (::fstatat(::dirfd(Listing), Entry->d_name, &Info, AT_SYMLINK_NOFOLLOW) != 0) {
                bAllRemoved = false;
                continue;
            }
            if (S_ISDIR(Info.st_mode)) {
                bAllRemoved = RemoveTreeAt(::dirfd(Listing), Entry->d_name) && bAllRemoved;
            } else {
                bAllRemoved = ::unlinkat(::dirfd(Listing), Entry->d_name, 0) == 0 && bAllRemoved;
            }
        }
        ::closedir(Listing);
        return ::unlinkat(Parent, Name, AT_REMOVEDIR) == 0 && bAllRemoved;
    }
} // namespace

namespace SafeFsDetail {
    bool SameName(const std::filesystem::path& A, const std::filesystem::path& B) { return A.native() == B.native(); }

    void CloseNative(const UniqueFileHandle::NativeType Handle) noexcept { ::close(static_cast<int>(Handle)); }
} // namespace SafeFsDetail

// --- SafeFs (POSIX) ---

bool SafeFs::IsReparsePoint(const std::filesystem::path& Path) {
    struct stat Info {};
    return ::lstat(Path.c_str(), &Info) == 0 && S_ISLNK(Info.st_mode);
}

Result<void> SafeFs::VerifyHandlePath(const UniqueFileHandle& Handle, const std::filesystem::path& Expected) {
    const std::filesystem::path Normal = Normalise(Expected);
    Result<DirFd> Folder = OpenFolder(Normal.parent_path());
    if (!Folder) {
        return std::unexpected(Folder.error());
    }
    if (!NameIsHandle(Folder->Get(), Normal.filename(), Fd(Handle))) {
        return MakeError(ErrorCode::InvalidState, "path " + ToUtf8(Normal) + " is not the open file (a symlink or a swapped name)");
    }
    return {};
}

Result<UniqueFileHandle> SafeFs::CreateNewFile(const std::filesystem::path& Target, const FileAccess Access) {
    const std::filesystem::path Normal = Normalise(Target);
    // The folders first, walked without following links: unlinking a name through a symlinked
    // folder would delete a file elsewhere.
    Result<DirFd> Folder = OpenFolder(Normal.parent_path());
    if (!Folder) {
        return std::unexpected(Folder.error());
    }
    const std::filesystem::path Name = Normal.filename();
    if (struct stat Existing {}; StatAt(Folder->Get(), Name, Existing)) {
        if (S_ISDIR(Existing.st_mode)) {
            return MakeError(ErrorCode::InvalidState, "a folder is in the way of " + ToUtf8(Target));
        }
        // A symlink or a hard link loses only its name here; whatever it pointed at is untouched.
        if (::unlinkat(Folder->Get(), Name.c_str(), 0) != 0 && errno != ENOENT) {
            return std::unexpected(ErrnoError(ErrorCode::IoError, "cannot remove the old " + ToUtf8(Target), errno));
        }
    }
    // O_EXCL + O_NOFOLLOW: anything that reappeared at the name (a raced-in link) makes this fail.
    const int Flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC | (Access == FileAccess::AppendShared ? O_APPEND : 0);
    const int Raw = OpenAt(Folder->Get(), Name.c_str(), Flags, S_IRUSR | S_IWUSR);
    if (Raw < 0) {
        return std::unexpected(ErrnoError(ErrorCode::IoError, "cannot create " + ToUtf8(Target), errno));
    }
    return UniqueFileHandle(Raw, Normal);
}

Result<void> SafeFs::WriteAll(const UniqueFileHandle& Handle, std::span<const std::uint8_t> Bytes) {
    if (!Handle) {
        return MakeError(ErrorCode::InvalidState, "write to a closed file");
    }
    while (!Bytes.empty()) {
        const ssize_t Written = ::write(Fd(Handle), Bytes.data(), Bytes.size());
        if (Written < 0 && errno == EINTR) {
            continue;
        }
        if (Written <= 0) {
            return std::unexpected(ErrnoError(ErrorCode::IoError, "file write failed", Written < 0 ? errno : EIO));
        }
        Bytes = Bytes.subspan(static_cast<std::size_t>(Written));
    }
    return {};
}

Result<void> SafeFs::Flush(const UniqueFileHandle& Handle) {
    if (!Handle) {
        return MakeError(ErrorCode::InvalidState, "flush of a closed file");
    }
    if (::fsync(Fd(Handle)) != 0) {
        return std::unexpected(ErrnoError(ErrorCode::IoError, "file flush failed", errno));
    }
    return {};
}

void SafeFs::DeleteOpenFile(const UniqueFileHandle& Handle) {
    if (!Handle || Handle.GetPath().empty()) {
        return;
    }
    Result<DirFd> Folder = OpenFolder(Handle.GetPath().parent_path());
    // Only if the name still refers to this file: never delete whatever replaced it.
    if (Folder && NameIsHandle(Folder->Get(), Handle.GetPath().filename(), Fd(Handle))) {
        ::unlinkat(Folder->Get(), Handle.GetPath().filename().c_str(), 0);
    }
}

Result<void> SafeFs::RenameHandle(const UniqueFileHandle& Handle, const std::filesystem::path& To, const bool bReplace) {
    if (!Handle || Handle.GetPath().empty()) {
        return MakeError(ErrorCode::InvalidState, "rename of a handle SafeFs didn't open");
    }
    const std::filesystem::path Source = Handle.GetPath();
    const std::filesystem::path Destination = Normalise(To);
    Result<DirFd> SourceFolder = OpenFolder(Source.parent_path());
    if (!SourceFolder) {
        return std::unexpected(SourceFolder.error());
    }
    if (!NameIsHandle(SourceFolder->Get(), Source.filename(), Fd(Handle))) {
        return MakeError(ErrorCode::InvalidState, "refusing to rename " + ToUtf8(Source) + ": the name no longer refers to the open file");
    }
    Result<DirFd> DestinationFolder = OpenFolder(Destination.parent_path());
    if (!DestinationFolder) {
        return std::unexpected(DestinationFolder.error());
    }
    const std::filesystem::path Name = Destination.filename();
    if (struct stat Existing {}; StatAt(DestinationFolder->Get(), Name, Existing)) {
        if (!bReplace) {
            return MakeError(ErrorCode::InvalidState, "cannot rename to " + ToUtf8(Destination) + ": it exists");
        }
        // A symlink at the destination is removed, never followed (rename would replace the link
        // name too; unlinking makes it explicit and also covers a symlink to a folder).
        if (S_ISLNK(Existing.st_mode) && ::unlinkat(DestinationFolder->Get(), Name.c_str(), 0) != 0 && errno != ENOENT) {
            return std::unexpected(ErrnoError(ErrorCode::IoError, "cannot remove the link at " + ToUtf8(Destination), errno));
        }
    }
    if (::renameat(SourceFolder->Get(), Source.filename().c_str(), DestinationFolder->Get(), Name.c_str()) != 0) {
        const int Number = errno;
        const ErrorCode Code = Number == EEXIST || Number == ENOTEMPTY ? ErrorCode::InvalidState : ErrorCode::IoError;
        return std::unexpected(ErrnoError(Code, "cannot rename to " + ToUtf8(Destination), Number));
    }
    // The rename is durable only once the folder's entries are on disk.
    ::fsync(DestinationFolder->Get());
    return {};
}

Result<void> SafeFs::Rename(const std::filesystem::path& From, const std::filesystem::path& To, const bool bReplace) {
    const std::filesystem::path Normal = Normalise(From);
    Result<DirFd> Folder = OpenFolder(Normal.parent_path());
    if (!Folder) {
        if (Folder.error().Code == ErrorCode::NotFound) {
            return MakeError(ErrorCode::NotFound, "nothing to rename at " + ToUtf8(From));
        }
        return std::unexpected(Folder.error());
    }
    struct stat Info {};
    if (!StatAt(Folder->Get(), Normal.filename(), Info)) {
        return MakeError(ErrorCode::NotFound, "nothing to rename at " + ToUtf8(From));
    }
    if (S_ISLNK(Info.st_mode)) {
        return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(From));
    }
    const int Flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (S_ISDIR(Info.st_mode) ? O_DIRECTORY : 0);
    const int Raw = OpenAt(Folder->Get(), Normal.filename().c_str(), Flags);
    if (Raw < 0) {
        const int Number = errno;
        if (Number == ELOOP) {
            return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + ToUtf8(From));
        }
        return std::unexpected(ErrnoError(Number == ENOENT ? ErrorCode::NotFound : ErrorCode::IoError, "cannot open " + ToUtf8(From), Number));
    }
    const UniqueFileHandle Source(Raw, Normal);
    return RenameHandle(Source, To, bReplace);
}

Result<void> SafeFs::RemoveTree(const std::filesystem::path& Dir) {
    const std::filesystem::path Normal = Normalise(Dir);
    struct stat Info {};
    if (::lstat(Normal.c_str(), &Info) != 0) {
        return {}; // missing is success
    }
    Result<DirFd> Parent = OpenFolder(Normal.parent_path());
    if (!Parent) {
        return std::unexpected(Parent.error());
    }
    if (!RemoveTreeAt(Parent->Get(), Normal.filename().c_str())) {
        return MakeError(ErrorCode::IoError, "could not delete everything under " + ToUtf8(Dir));
    }
    return {};
}

} // namespace unsignedhx
