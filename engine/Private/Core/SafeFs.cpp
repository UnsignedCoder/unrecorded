#include "engine/Public/Core/SafeFs.h"

#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

#include "engine/Private/Core/SafeFsDetail.h"
#include "engine/Public/Core/FsNoThrow.h"

// The portable half of SafeFs: trusted roots, normalisation and the link chain check. The
// operations that touch the filesystem are in Private/Platform/<Platform>/SafeFs.cpp (ADR-0251).

namespace unsignedhx {

namespace {
    /** Guards TrustedRoots. */
    std::mutex RootsMutex;
    /** Registered roots, lexically normalised. */
    std::vector<std::filesystem::path> TrustedRoots;
} // namespace

namespace SafeFsDetail {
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

    bool IsUnder(const std::filesystem::path& Path, const std::filesystem::path& Root) {
        auto P = Path.begin();
        for (auto R = Root.begin(); R != Root.end(); ++R, ++P) {
            if (P == Path.end() || !SameName(*P, *R)) {
                return false;
            }
        }
        return true;
    }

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

    bool IsBelowRoot(const std::filesystem::path& Normal) {
        const std::filesystem::path Root = FindRoot(Normal);
        return !Root.empty() && !SameName(Normal, Root);
    }

    Result<void> CheckChain(const std::filesystem::path& Normal, const bool bIncludeLeaf) {
        const std::filesystem::path Root = FindRoot(Normal);
        if (Root.empty()) {
            if (bIncludeLeaf && SafeFs::IsReparsePoint(Normal)) {
                return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + FsNoThrow::ToUtf8(Normal));
            }
            return {};
        }
        std::filesystem::path Current = bIncludeLeaf ? Normal : Normal.parent_path();
        // Walk up to (not including) the root; stop if the walk ever leaves it.
        while (IsUnder(Current, Root) && !SameName(Current, Root)) {
            if (SafeFs::IsReparsePoint(Current)) {
                return MakeError(ErrorCode::InvalidState, "refusing a junction or symlink at " + FsNoThrow::ToUtf8(Current));
            }
            Current = Current.parent_path();
        }
        return {};
    }
} // namespace SafeFsDetail

// --- UniqueFileHandle ---

UniqueFileHandle::UniqueFileHandle(UniqueFileHandle&& Other) noexcept
    : Handle(std::exchange(Other.Handle, Invalid)), Path(std::move(Other.Path)) {}

UniqueFileHandle& UniqueFileHandle::operator=(UniqueFileHandle&& Other) noexcept {
    if (this != &Other) {
        Reset();
        Handle = std::exchange(Other.Handle, Invalid);
        Path = std::move(Other.Path);
    }
    return *this;
}

UniqueFileHandle::~UniqueFileHandle() { Reset(); }

UniqueFileHandle::NativeType UniqueFileHandle::Release() { return std::exchange(Handle, Invalid); }

void UniqueFileHandle::Reset() {
    if (Handle != Invalid) {
        SafeFsDetail::CloseNative(Handle);
        Handle = Invalid;
    }
}

// --- SafeFs: roots and checks ---

void SafeFs::AddTrustedRoot(const std::filesystem::path& Root) {
    const std::filesystem::path Normal = SafeFsDetail::Normalise(Root);
    std::scoped_lock Lock(RootsMutex);
    for (const std::filesystem::path& Existing : TrustedRoots) {
        if (SafeFsDetail::SameName(Existing, Normal)) {
            return;
        }
    }
    TrustedRoots.push_back(Normal);
}

void SafeFs::ClearTrustedRoots() {
    std::scoped_lock Lock(RootsMutex);
    TrustedRoots.clear();
}

Result<void> SafeFs::RefuseLinks(const std::filesystem::path& Target) { return SafeFsDetail::CheckChain(SafeFsDetail::Normalise(Target), true); }

} // namespace unsignedhx
