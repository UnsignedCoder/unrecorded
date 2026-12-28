#include "engine/Public/Update/UpdateChecker.h"

#include <charconv>
#include <format>
#include <fstream>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

namespace {
    /** Splits on '.', keeping empty parts (so "1..2" fails validation). */
    std::vector<std::string_view> SplitDots(std::string_view Text) {
        std::vector<std::string_view> Parts;
        std::size_t Start = 0;
        while (true) {
            const std::size_t Dot = Text.find('.', Start);
            Parts.push_back(Text.substr(Start, Dot == std::string_view::npos ? std::string_view::npos : Dot - Start));
            if (Dot == std::string_view::npos) {
                return Parts;
            }
            Start = Dot + 1;
        }
    }

    /** A semver numeric identifier: digits only, no leading zero, below 2^31. */
    std::optional<std::uint32_t> ParseNumber(std::string_view Part) {
        if (Part.empty() || Part.size() > 10 || (Part.size() > 1 && Part[0] == '0')) {
            return std::nullopt;
        }
        std::uint32_t Value = 0;
        const auto [End, Ec] = std::from_chars(Part.data(), Part.data() + Part.size(), Value);
        if (Ec != std::errc() || End != Part.data() + Part.size() || Value > 0x7FFFFFFFu) {
            return std::nullopt;
        }
        return Value;
    }

    /** True if every character is [0-9A-Za-z-] and the identifier isn't empty. */
    bool IsIdentifier(std::string_view Part) {
        if (Part.empty()) {
            return false;
        }
        for (const char C : Part) {
            const bool bOk = (C >= '0' && C <= '9') || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || C == '-';
            if (!bOk) {
                return false;
            }
        }
        return true;
    }

    /** True if the identifier is all digits. */
    bool IsNumeric(std::string_view Part) {
        return !Part.empty() && Part.find_first_not_of("0123456789") == std::string_view::npos;
    }
} // namespace

// --- SemVer ---

std::optional<SemVer> SemVer::Parse(std::string_view Text) {
    if (Text.size() > 64) {
        return std::nullopt;
    }
    if (!Text.empty() && Text[0] == 'v') {
        Text.remove_prefix(1);
    }
    // Build metadata: validated, then dropped (it has no precedence).
    if (const std::size_t Plus = Text.find('+'); Plus != std::string_view::npos) {
        for (const std::string_view Part : SplitDots(Text.substr(Plus + 1))) {
            if (!IsIdentifier(Part)) {
                return std::nullopt;
            }
        }
        Text = Text.substr(0, Plus);
    }
    std::string_view Pre;
    if (const std::size_t Dash = Text.find('-'); Dash != std::string_view::npos) {
        Pre = Text.substr(Dash + 1);
        Text = Text.substr(0, Dash);
        for (const std::string_view Part : SplitDots(Pre)) {
            if (!IsIdentifier(Part) || (IsNumeric(Part) && !ParseNumber(Part))) {
                return std::nullopt;
            }
        }
    }
    const std::vector<std::string_view> Core = SplitDots(Text);
    if (Core.size() != 3) {
        return std::nullopt;
    }
    const auto Major = ParseNumber(Core[0]);
    const auto Minor = ParseNumber(Core[1]);
    const auto Patch = ParseNumber(Core[2]);
    if (!Major || !Minor || !Patch) {
        return std::nullopt;
    }
    return SemVer{*Major, *Minor, *Patch, std::string(Pre)};
}

std::strong_ordering SemVer::operator<=>(const SemVer& Other) const {
    if (const auto C = std::tie(Major, Minor, Patch) <=> std::tie(Other.Major, Other.Minor, Other.Patch); C != 0) {
        return C;
    }
    // A pre-release has lower precedence than the release itself.
    if (PreRelease.empty() || Other.PreRelease.empty()) {
        return PreRelease.empty() <=> Other.PreRelease.empty();
    }
    const std::vector<std::string_view> A = SplitDots(PreRelease);
    const std::vector<std::string_view> B = SplitDots(Other.PreRelease);
    for (std::size_t I = 0; I < A.size() && I < B.size(); ++I) {
        const bool bNumA = IsNumeric(A[I]);
        const bool bNumB = IsNumeric(B[I]);
        if (bNumA && bNumB) {
            // Compared as digit strings, not through ParseNumber: a SemVer built directly (not by
            // Parse) can hold a number past its range, and dereferencing that empty optional was
            // undefined behaviour. Leading zeros dropped, then shorter is smaller, then by digits.
            std::string_view NumA = A[I];
            std::string_view NumB = B[I];
            while (NumA.size() > 1 && NumA.front() == '0') {
                NumA.remove_prefix(1);
            }
            while (NumB.size() > 1 && NumB.front() == '0') {
                NumB.remove_prefix(1);
            }
            if (const auto C = NumA.size() <=> NumB.size(); C != 0) {
                return C;
            }
            if (const auto C = NumA.compare(NumB) <=> 0; C != 0) {
                return C;
            }
        } else if (bNumA != bNumB) {
            return bNumA ? std::strong_ordering::less : std::strong_ordering::greater; // numbers sort first
        } else if (const auto C = A[I].compare(B[I]) <=> 0; C != 0) {
            return C;
        }
    }
    return A.size() <=> B.size();
}

std::string SemVer::ToString() const {
    std::string Out = std::format("{}.{}.{}", Major, Minor, Patch);
    if (!PreRelease.empty()) {
        Out += "-" + PreRelease;
    }
    return Out;
}

// --- UpdateChecker ---

UpdateChecker::UpdateChecker(SendFn InSend, std::filesystem::path InStateFile, std::string InCurrentVersion)
    : Send(std::move(InSend)), StateFile(std::move(InStateFile)), CurrentVersion(std::move(InCurrentVersion)) {}

Result<UpdateInfo> UpdateChecker::ParseLatestRelease(const std::string_view Json) {
    Result<nlohmann::json> Doc = ParseJson(Json, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxResponseBytes});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (!Doc->is_object()) {
        return MakeError(ErrorCode::ParseError, "release: not a JSON object");
    }
    const auto Flag = [&](const char* Key) {
        const auto It = Doc->find(Key);
        return It != Doc->end() && It->is_boolean() && It->get<bool>();
    };
    if (Flag("draft") || Flag("prerelease")) {
        return MakeError(ErrorCode::ParseError, "release: a draft or pre-release is never offered");
    }
    const auto TagIt = Doc->find("tag_name");
    if (TagIt == Doc->end() || !TagIt->is_string()) {
        return MakeError(ErrorCode::ParseError, "release: no tag_name");
    }
    const std::string Tag = TagIt->get<std::string>();
    // Strict: "v" + semver, nothing else. The tag becomes part of a URL we open.
    if (!Tag.starts_with('v')) {
        return MakeError(ErrorCode::ParseError, "release: tag_name must look like v1.2.3");
    }
    const std::optional<SemVer> Version = SemVer::Parse(Tag);
    if (!Version) {
        return MakeError(ErrorCode::ParseError, "release: tag_name is not a semantic version");
    }
    for (const char C : Tag) {
        const bool bUrlSafe = (C >= '0' && C <= '9') || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || C == '.' || C == '-' || C == '+';
        if (!bUrlSafe) {
            return MakeError(ErrorCode::ParseError, "release: unexpected character in tag_name");
        }
    }
    std::string PageTag = Tag;
    if (const std::size_t Plus = PageTag.find('+'); Plus != std::string::npos) {
        PageTag.replace(Plus, 1, "%2B"); // '+' is literal in a path, but encode it so no reader turns it into a space
    }
    return UpdateInfo{.Version = Version->ToString(), .Tag = Tag, .PageUrl = std::string(ReleasePagePrefix) + PageTag};
}

bool UpdateChecker::IsNewer(const std::string_view Candidate, const std::string_view Current) {
    const std::optional<SemVer> A = SemVer::Parse(Candidate);
    const std::optional<SemVer> B = SemVer::Parse(Current);
    return A && B && *A > *B;
}

Result<UpdateCheckResult> UpdateChecker::Check(const bool bForce, const std::chrono::system_clock::time_point Now, const std::stop_token& Token) {
    if (!Send) {
        return MakeError(ErrorCode::InvalidState, "update check: no transport");
    }
    if (!bForce) {
        const auto Last = ReadLastCheck();
        // A last check in the future (clock moved back) counts as due.
        if (Last && *Last <= Now && Now - *Last < CheckInterval) {
            return UpdateCheckResult{.bSkippedRecentlyChecked = true};
        }
    }

    HttpRequest Request;
    Request.Url = LatestReleaseUrl;
    Request.Timeout = std::chrono::seconds(10);
    Request.MaxResponseBytes = MaxResponseBytes;
    Request.MaxRetries = 0;          // once a day is plenty; no retry storms against the API
    Request.bFollowRedirects = false; // the host is pinned: a redirect is an error, not a new destination
    Request.Headers["Accept"] = "application/vnd.github+json";
    Request.Headers["X-GitHub-Api-Version"] = "2022-11-28";
    Request.Headers["User-Agent"] = std::format("Unrecorded/{}", CurrentVersion); // GitHub requires a UA; no machine data
    Result<HttpResponse> Response = Send(Request, Token);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    WriteLastCheck(Now); // an answer of any kind counts as a check (no hammering after errors)
    if (Response->Status == 404) {
        YTM_LOG(LogUpdate, Info, "No release published yet");
        return UpdateCheckResult{};
    }
    if (Response->Status != 200) {
        return MakeError(ErrorCode::HttpError, std::format("update check: GitHub answered {}", Response->Status), static_cast<int>(Response->Status));
    }
    Result<UpdateInfo> Latest = ParseLatestRelease(Response->Body);
    if (!Latest) {
        return std::unexpected(Latest.error());
    }
    if (!IsNewer(Latest->Version, CurrentVersion)) {
        YTM_LOG(LogUpdate, Info, "Up to date ({} is the latest release, this is {})", Latest->Version, CurrentVersion);
        return UpdateCheckResult{};
    }
    YTM_LOG(LogUpdate, Info, "Unrecorded {} is available (this is {})", Latest->Version, CurrentVersion);
    return UpdateCheckResult{.Update = std::move(*Latest)};
}

std::optional<std::chrono::system_clock::time_point> UpdateChecker::ReadLastCheck() const {
    if (StateFile.empty()) {
        return LastCheckInMemory;
    }
    std::ifstream File(StateFile, std::ios::binary);
    if (!File) {
        return std::nullopt;
    }
    std::string Text((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    if (Text.size() > 4096) {
        return std::nullopt;
    }
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 4, .MaxBytes = 4096});
    if (!Doc || !Doc->is_object() || !Doc->contains("last_check") || !(*Doc)["last_check"].is_number_integer()) {
        return std::nullopt;
    }
    return std::chrono::system_clock::time_point(std::chrono::seconds((*Doc)["last_check"].get<std::int64_t>()));
}

void UpdateChecker::WriteLastCheck(const std::chrono::system_clock::time_point When) {
    LastCheckInMemory = When;
    if (StateFile.empty()) {
        return;
    }
    const std::int64_t Seconds = std::chrono::duration_cast<std::chrono::seconds>(When.time_since_epoch()).count();
    const std::string Text = nlohmann::json({{"last_check", Seconds}}).dump();
    if (Result<void> Written = WriteFileAtomic(StateFile, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size())); !Written) {
        YTM_LOG(LogUpdate, Warning, "Couldn't save the update-check time: {}", Written.error().ToString());
    }
}

} // namespace unsignedhx
