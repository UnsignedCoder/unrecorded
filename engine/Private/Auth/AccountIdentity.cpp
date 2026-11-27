#include "engine/Public/Auth/AccountIdentity.h"

#include <algorithm>
#include <format>

#include "engine/Public/Crypto/Hash.h"

namespace unsignedhx {

bool AccountIdentity::IsValidPageId(const std::string_view Candidate) {
    if (Candidate.size() < 10 || Candidate.size() > 32) {
        return false;
    }
    return std::ranges::all_of(Candidate, [](const char C) { return C >= '0' && C <= '9'; });
}

Result<AccountIdentity> AccountIdentity::Make(const int InAuthUser, std::string InPageId) {
    if (InAuthUser < 0 || InAuthUser > MaxAuthUser) {
        return MakeError(ErrorCode::InvalidArgument, "AuthUser index out of range");
    }
    if (!InPageId.empty() && !IsValidPageId(InPageId)) {
        return MakeError(ErrorCode::InvalidArgument, "brand account id is not a page id");
    }
    AccountIdentity Out;
    Out.AuthUser = InAuthUser;
    Out.PageId = std::move(InPageId);
    return Out;
}

std::string AccountIdentity::StorageSuffix() const {
    if (IsDefault()) {
        return {};
    }
    const auto Digest = Hash::Sha256(std::format("authuser={}|pageid={}", AuthUser, PageId));
    return "-" + Hash::ToHex(std::span<const std::uint8_t>(Digest.data(), 8));
}

} // namespace unsignedhx
