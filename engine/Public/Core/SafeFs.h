#pragma once
#include <cstdint>
#include <filesystem>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Owns one Win32 file or directory HANDLE and closes it on destruction.
     *
     * Kept as `void*` so this header doesn't pull in windows.h. Movable, not copyable.
     */
    class UniqueFileHandle {
    public:
        /** @brief An empty (invalid) handle. */
        UniqueFileHandle() = default;
        /** @param InHandle A valid HANDLE this object now owns. */
        explicit UniqueFileHandle(void* InHandle) : Handle(InHandle) {}
        /** @brief Transfers ownership. */
        UniqueFileHandle(UniqueFileHandle&& Other) noexcept;
        /** @brief Closes the current handle and takes Other's. */
        UniqueFileHandle& operator=(UniqueFileHandle&& Other) noexcept;
        UniqueFileHandle(const UniqueFileHandle&) = delete;
        UniqueFileHandle& operator=(const UniqueFileHandle&) = delete;
        /** @brief Closes the handle. */
        ~UniqueFileHandle();

        /** @brief The raw HANDLE (still owned by this object). */
        void* Get() const { return Handle; }
        /** @brief Gives up ownership without closing. */
        void* Release();
        /** @brief Closes the handle now (no-op when empty). */
        void Reset();
        /** @brief True while a handle is held. */
        explicit operator bool() const { return Handle != nullptr; }

    private:
        /** The owned HANDLE, or nullptr. */
        void* Handle = nullptr;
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
     * - **Never follow the leaf.** Files are opened with `FILE_FLAG_OPEN_REPARSE_POINT`; a handle
     *   that turns out to be a reparse point (by `FileAttributeTagInfo`, read from the handle, not
     *   the path) is refused.
     * - **No links below a trusted root.** Paths::Initialise registers the data roots (AddTrustedRoot).
     *   Every component between a target and its root must be a plain file or folder; the root
     *   itself and anything above it (a user who junctioned AppData to another drive) is trusted.
     * - **Check the handle, not the name.** After opening, `GetFinalPathNameByHandleW` must equal
     *   the root's final path plus the expected relative tail, so a component swapped for a
     *   junction between the check and the open is caught (TOCTOU).
     * - **Rename by handle.** Renames use `SetFileInformationByHandle(FileRenameInfo)` on the
     *   verified source handle while a handle to the destination folder, opened without
     *   `FILE_SHARE_DELETE`, pins that folder (and so its ancestors) in place.
     * - **Fresh files are new files.** CreateNewFile unlinks whatever sits at the name (a link is
     *   removed, never followed; a hard link loses only its name) and creates with `CREATE_NEW`.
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
         * @brief True if Path itself is a junction, symlink or other reparse point (never followed).
         * @param Path Any path; false when it doesn't exist.
         */
        static bool IsReparsePoint(const std::filesystem::path& Path);

        /**
         * @brief Refuses a path whose existing components below its trusted root include a reparse point.
         *
         * Without a registered root covering Target, only Target itself is checked.
         * @param Target File or folder path (it doesn't have to exist).
         * @return InvalidState naming the offending component, or success.
         */
        static Result<void> RefuseLinks(const std::filesystem::path& Target);

        /**
         * @brief Checks that an open handle really is Expected (no link anywhere below the root).
         * @param Handle An open file or directory HANDLE.
         * @param Expected The path the caller meant to open.
         */
        static Result<void> VerifyHandlePath(void* Handle, const std::filesystem::path& Expected);

        // --- Operations ---

        /**
         * @brief Opens an existing file or folder without following a reparse point at the leaf.
         * @param Path What to open.
         * @param Access Win32 access mask (DELETE is needed to rename through the handle).
         * @param ShareMode Win32 share mode.
         * @param bDirectory True to open a folder (adds FILE_FLAG_BACKUP_SEMANTICS); must match what exists.
         * @return The verified handle; NotFound when missing; InvalidState when it is a link.
         */
        static Result<UniqueFileHandle> OpenNoFollow(const std::filesystem::path& Path, std::uint32_t Access, std::uint32_t ShareMode,
                                                     bool bDirectory);

        /**
         * @brief Creates Target as a brand-new file, unlinking whatever had that name first.
         *
         * An existing link is removed (its target is untouched), a real folder is an error.
         * The handle always includes DELETE so a failed verification deletes exactly this file.
         * @param Target File to create; its parent must exist.
         * @param Access Win32 access mask (GENERIC_WRITE typically).
         * @param ShareMode Win32 share mode (0 for temp files).
         */
        static Result<UniqueFileHandle> CreateNewFile(const std::filesystem::path& Target, std::uint32_t Access, std::uint32_t ShareMode);

        /**
         * @brief Renames an already-open (and verified) file or folder to To.
         *
         * A link at To is unlinked first when bReplace is set (a rename replaces only the name
         * anyway; unlinking makes that explicit and also covers a directory junction, which a
         * rename can't replace). To's folder is opened, verified and held without
         * FILE_SHARE_DELETE for the duration of the rename.
         * @param Handle HANDLE opened with DELETE access.
         * @param To New full path.
         * @param bReplace Replace an existing file at To.
         */
        static Result<void> RenameHandle(void* Handle, const std::filesystem::path& To, bool bReplace);

        /**
         * @brief Link-safe replacement for `MoveFileExW`/`std::filesystem::rename` within one volume.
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
