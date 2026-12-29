#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Owns one open file or folder and closes it on destruction.
     *
     * The native value is a Win32 `HANDLE` on Windows and a file descriptor on POSIX, stored as an
     * integer so this header pulls in neither windows.h nor unistd.h (ADR-0251). `Invalid` (-1) is
     * never a valid value on either platform. The handle also remembers the path SafeFs opened it
     * under: POSIX has no rename or delete by descriptor, so those operations re-check that the
     * name still refers to this file (same device and inode) before acting on the name.
     * Movable, not copyable.
     */
    class UniqueFileHandle {
    public:
        /** @brief The platform value: `HANDLE` (reinterpret_cast) on Windows, `int` fd on POSIX. */
        using NativeType = std::intptr_t;
        /** @brief The empty value (INVALID_HANDLE_VALUE on Windows, -1 on POSIX). */
        static constexpr NativeType Invalid = -1;

        /** @brief An empty (invalid) handle. */
        UniqueFileHandle() = default;
        /**
         * @param InHandle A valid native handle this object now owns.
         * @param InPath The path it was opened under (needed for rename and delete on POSIX).
         */
        explicit UniqueFileHandle(NativeType InHandle, std::filesystem::path InPath = {}) : Handle(InHandle), Path(std::move(InPath)) {}
        /** @brief Transfers ownership. */
        UniqueFileHandle(UniqueFileHandle&& Other) noexcept;
        /** @brief Closes the current handle and takes Other's. */
        UniqueFileHandle& operator=(UniqueFileHandle&& Other) noexcept;
        UniqueFileHandle(const UniqueFileHandle&) = delete;
        UniqueFileHandle& operator=(const UniqueFileHandle&) = delete;
        /** @brief Closes the handle. */
        ~UniqueFileHandle();

        /** @brief The raw native value (still owned by this object). */
        NativeType Get() const { return Handle; }
        /** @brief The path SafeFs opened this handle under (empty for adopted handles). */
        const std::filesystem::path& GetPath() const { return Path; }
        /** @brief Gives up ownership without closing. */
        NativeType Release();
        /** @brief Closes the handle now (no-op when empty). */
        void Reset();
        /** @brief True while a handle is held. */
        explicit operator bool() const { return Handle != Invalid; }

    private:
        /** The owned native handle, or Invalid. */
        NativeType Handle = Invalid;
        /** Where SafeFs opened it (lexically normalised), or empty. */
        std::filesystem::path Path;
    };

    /** @brief What a fresh file is opened for (SafeFs::CreateNewFile). */
    enum class FileAccess {
        /** Write only, no sharing on Windows, and deletable through the handle (temp files). */
        WriteExclusive,
        /** Append only, readable by others while open, not deletable through the handle (the live log). */
        AppendShared,
    };

    /**
     * @brief Link-safe file primitives: every rename, replace and fresh file the engine writes goes
     *        through these so a planted junction, symlink or hard link can't redirect it (M0-10).
     *
     * The attack (James Forshaw's symbolic-link testing toolkit, the Windows Installer/Defender/
     * Windows Error Reporting rename-and-junction CVEs) needs a privileged process writing into a
     * folder a less privileged one controls. Unrecorded runs as the user, so a same-user attacker
     * gains nothing; the rules exist so no future elevated component (an updater, an installer
     * repair) inherits link-following file code, and so a stray junction can never make us write
     * outside our data roots.
     *
     * The rules, applied by every function here:
     * - **Never follow the leaf.** Windows opens with `FILE_FLAG_OPEN_REPARSE_POINT` and refuses a
     *   handle that turns out to be a reparse point (read from the handle, not the path). POSIX
     *   opens with `O_NOFOLLOW`.
     * - **No links below a trusted root.** Paths::Initialise registers the data roots (AddTrustedRoot).
     *   Every component between a target and its root must be a plain file or folder; the root
     *   itself and anything above it (a user who junctioned AppData to another drive) is trusted.
     * - **Check the handle, not the name.** Windows compares `GetFinalPathNameByHandleW` with the
     *   root's final path plus the expected tail. POSIX walks from the root with `openat` and
     *   `O_NOFOLLOW | O_DIRECTORY` one component at a time, so no component can be swapped for a
     *   link between the check and the open (TOCTOU).
     * - **Rename by handle.** Windows renames with `SetFileInformationByHandle(FileRenameInfo)`
     *   while the destination folder is pinned (opened without `FILE_SHARE_DELETE`). POSIX has
     *   no rename by descriptor: it checks that the source name still refers to the open file
     *   (device and inode) inside the walked folder, then `renameat`s between the two folder
     *   descriptors and `fsync`s the destination folder.
     * - **Fresh files are new files.** CreateNewFile unlinks whatever sits at the name (a link is
     *   removed, never followed; a hard link loses only its name) and creates with `CREATE_NEW`
     *   (Windows) or `O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC`, mode 0600 (POSIX).
     *
     * Name comparison follows the filesystem: case-insensitive ordinal on Windows (NTFS), byte
     * for byte on POSIX (ext4, f2fs).
     *
     * Implementations: `Private/Core/SafeFs.cpp` (roots and the chain check, portable),
     * `Private/Platform/Win/SafeFs.cpp` and `Private/Platform/Posix/SafeFs.cpp` (ADR-0251).
     *
     * @note Thread-safe: the trusted-root list has its own lock; the rest is stateless.
     * @see docs/SECURITY.md (M0-10), ADR-0141, AtomicFileWriter
     */
    class SafeFs {
    public:
        // --- Trusted roots ---

        /**
         * @brief Registers a folder whose contents must be link-free (the folder itself is trusted).
         * @param Root Absolute path; duplicates are ignored.
         */
        static void AddTrustedRoot(const std::filesystem::path& Root);

        /** @brief Forgets every trusted root (tests). */
        static void ClearTrustedRoots();

        // --- Checks ---

        /**
         * @brief True if Path itself is a link: a junction, symlink or other reparse point on
         *        Windows, a symbolic link on POSIX (never followed).
         * @param Path Any path; false when it doesn't exist.
         */
        static bool IsReparsePoint(const std::filesystem::path& Path);

        /**
         * @brief Refuses a path whose existing components below its trusted root include a link.
         *
         * Without a registered root covering Target, only Target itself is checked.
         * @param Target File or folder path (it doesn't have to exist).
         * @return InvalidState naming the offending component, or success.
         */
        static Result<void> RefuseLinks(const std::filesystem::path& Target);

        /**
         * @brief Checks that an open handle really is Expected (no link anywhere below the root).
         * @param Handle An open file or folder.
         * @param Expected The path the caller meant to open.
         */
        static Result<void> VerifyHandlePath(const UniqueFileHandle& Handle, const std::filesystem::path& Expected);

        // --- Operations ---

        /**
         * @brief Creates Target as a brand-new file, unlinking whatever had that name first.
         *
         * An existing link is removed (its target is untouched), a real folder is an error.
         * @param Target File to create; its parent must exist.
         * @param Access What the file is for (a private temp file or the shared live log).
         */
        static Result<UniqueFileHandle> CreateNewFile(const std::filesystem::path& Target, FileAccess Access);

        /**
         * @brief Writes every byte to an open file (retrying short writes).
         * @param Handle A file from CreateNewFile.
         * @param Bytes Data to write.
         */
        static Result<void> WriteAll(const UniqueFileHandle& Handle, std::span<const std::uint8_t> Bytes);

        /**
         * @brief Flushes an open file's data to the disk (`FlushFileBuffers` / `fsync`).
         * @param Handle An open file.
         */
        static Result<void> Flush(const UniqueFileHandle& Handle);

        /**
         * @brief Deletes the file behind an open handle (best effort, never a different file).
         *
         * Windows deletes through the handle (it needs DELETE access: FileAccess::WriteExclusive).
         * POSIX unlinks the name the handle was opened under only if it still refers to this file.
         * @param Handle A file from CreateNewFile.
         */
        static void DeleteOpenFile(const UniqueFileHandle& Handle);

        /**
         * @brief Renames an already-open (and verified) file or folder to To.
         *
         * A link at To is unlinked first when bReplace is set (a rename replaces only the name
         * anyway; unlinking makes that explicit and also covers a directory junction, which a
         * rename can't replace). To's folder is opened, verified and held for the rename; on
         * POSIX it is `fsync`ed afterwards so the new name is durable.
         * @param Handle A file or folder opened by SafeFs (WriteExclusive on Windows: needs DELETE).
         * @param To New full path.
         * @param bReplace Replace an existing file at To.
         */
        static Result<void> RenameHandle(const UniqueFileHandle& Handle, const std::filesystem::path& To, bool bReplace);

        /**
         * @brief Link-safe replacement for `MoveFileExW`/`rename` within one volume.
         * @param From Existing file or folder (refused if it, or a component below its root, is a link).
         * @param To New full path.
         * @param bReplace Replace an existing file at To.
         */
        static Result<void> Rename(const std::filesystem::path& From, const std::filesystem::path& To, bool bReplace);

        /**
         * @brief Deletes a folder tree without ever descending through a junction or symlink.
         *
         * Links inside the tree (and Dir itself, if it is one) are unlinked; their targets are
         * never touched. Missing Dir is success.
         * @param Dir Folder to delete.
         * @return IoError after trying everything if anything was left behind.
         */
        static Result<void> RemoveTree(const std::filesystem::path& Dir);
    };
} // namespace unsignedhx
