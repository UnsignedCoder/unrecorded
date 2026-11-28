#include "engine/Public/Migration/MigrationTypes.h"

#include <algorithm>
#include <span>

#include <nlohmann/json.hpp>

#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Migration/TrackMatcher.h"

namespace unsignedhx {

namespace {
    /** A string member of Json, cleaned, or empty when absent or of another type. */
    std::string Str(const nlohmann::json& Json, const char* Name, const std::size_t MaxBytes = 300) {
        if (!Json.is_object()) {
            return {};
        }
        const auto It = Json.find(Name);
        if (It == Json.end() || !It->is_string()) {
            return {};
        }
        return CleanText(It->get<std::string>(), MaxBytes);
    }

    int Int(const nlohmann::json& Json, const char* Name, const int Min, const int Max) {
        if (!Json.is_object()) {
            return 0;
        }
        const auto It = Json.find(Name);
        if (It == Json.end() || !It->is_number_integer()) {
            return 0;
        }
        const std::int64_t Value = It->get<std::int64_t>();
        return static_cast<int>(std::clamp<std::int64_t>(Value, Min, Max));
    }

    bool Bool(const nlohmann::json& Json, const char* Name) {
        if (!Json.is_object()) {
            return false;
        }
        const auto It = Json.find(Name);
        return It != Json.end() && It->is_boolean() && It->get<bool>();
    }
} // namespace

std::string CleanText(const std::string& Text, const std::size_t MaxBytes) {
    std::string Out;
    Out.reserve(std::min(Text.size(), MaxBytes));
    for (const char C : Text) {
        const auto U = static_cast<unsigned char>(C);
        if (U < 0x20 || U == 0x7F) {
            Out.push_back(' '); // tabs, newlines and other controls: one line of plain text
            continue;
        }
        Out.push_back(C);
    }
    if (Out.size() > MaxBytes) {
        std::size_t Cut = MaxBytes;
        while (Cut > 0 && (static_cast<unsigned char>(Out[Cut]) & 0xC0) == 0x80) {
            --Cut; // never split a UTF-8 sequence
        }
        Out.resize(Cut);
    }
    return Out;
}

bool IsValidVideoId(const std::string& Id) {
    return Id.size() == 11 && std::ranges::all_of(Id, [](const char C) {
               return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_' || C == '-';
           });
}

bool IsValidSpotifyId(const std::string& Id) {
    return Id.size() == 22 && std::ranges::all_of(Id, [](const char C) { return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9'); });
}

std::string SourceTrack::Key() const {
    if (IsValidSpotifyId(Id)) {
        return "sp:" + Id;
    }
    const std::string Basis = TrackMatcher::NormaliseTitle(Title) + "|" + (Artists.empty() ? std::string() : TrackMatcher::NormaliseArtist(Artists.front()));
    const std::array<std::uint8_t, 32> Digest = Hash::Sha256(Basis);
    return "x:" + Hash::ToHex(std::span(Digest.data(), 8));
}

std::string SourceTrack::ArtistsText() const {
    std::string Out;
    for (const std::string& Name : Artists) {
        if (!Out.empty()) {
            Out += ", ";
        }
        Out += Name;
    }
    return Out;
}

const char* MatchConfidenceName(const MatchConfidence Value) {
    switch (Value) {
        case MatchConfidence::Pending: return "pending";
        case MatchConfidence::Matched: return "matched";
        case MatchConfidence::Uncertain: return "uncertain";
        case MatchConfidence::NotFound: return "not_found";
    }
    return "pending";
}

MatchConfidence MatchConfidenceFromName(const std::string& Name) {
    if (Name == "matched") {
        return MatchConfidence::Matched;
    }
    if (Name == "uncertain") {
        return MatchConfidence::Uncertain;
    }
    if (Name == "not_found") {
        return MatchConfidence::NotFound;
    }
    return MatchConfidence::Pending;
}

nlohmann::json ToJson(const SourceTrack& Value) {
    nlohmann::json J = {{"id", Value.Id}, {"title", Value.Title}, {"artists", Value.Artists}, {"album", Value.Album}};
    if (Value.DurationMs > 0) {
        J["duration_ms"] = Value.DurationMs;
    }
    if (Value.bExplicit) {
        J["explicit"] = true;
    }
    if (!Value.Isrc.empty()) {
        J["isrc"] = Value.Isrc;
    }
    return J;
}

SourceTrack SourceTrackFromJson(const nlohmann::json& Json) {
    SourceTrack T;
    T.Id = Str(Json, "id", 64);
    T.Title = Str(Json, "title");
    T.Album = Str(Json, "album");
    T.DurationMs = Int(Json, "duration_ms", 0, 24 * 3600 * 1000);
    T.bExplicit = Bool(Json, "explicit");
    T.Isrc = Str(Json, "isrc", 16);
    if (Json.is_object()) {
        if (const auto It = Json.find("artists"); It != Json.end() && It->is_array()) {
            for (const nlohmann::json& A : *It) {
                if (A.is_string() && T.Artists.size() < 16) {
                    T.Artists.push_back(CleanText(A.get<std::string>()));
                }
            }
        }
    }
    return T;
}

nlohmann::json ToJson(const MatchCandidate& Value) {
    return {{"video_id", Value.VideoId}, {"title", Value.Title},       {"artists", Value.Artists},
            {"album", Value.Album},      {"duration", Value.DurationSeconds}, {"explicit", Value.bExplicit},
            {"score", Value.Score}};
}

MatchCandidate MatchCandidateFromJson(const nlohmann::json& Json) {
    MatchCandidate C;
    C.VideoId = Str(Json, "video_id", 11);
    if (!IsValidVideoId(C.VideoId)) {
        C.VideoId.clear();
    }
    C.Title = Str(Json, "title");
    C.Artists = Str(Json, "artists");
    C.Album = Str(Json, "album");
    C.DurationSeconds = Int(Json, "duration", 0, 24 * 3600);
    C.bExplicit = Bool(Json, "explicit");
    if (Json.is_object()) {
        if (const auto It = Json.find("score"); It != Json.end() && It->is_number()) {
            C.Score = std::clamp(It->get<double>(), 0.0, 1.0);
        }
    }
    return C;
}

nlohmann::json ToJson(const MatchOutcome& Value) {
    nlohmann::json Candidates = nlohmann::json::array();
    for (const MatchCandidate& C : Value.Candidates) {
        Candidates.push_back(ToJson(C));
    }
    return {{"confidence", MatchConfidenceName(Value.Confidence)}, {"video_id", Value.VideoId}, {"score", Value.Score},
            {"candidates", std::move(Candidates)},                  {"user_chosen", Value.bUserChosen}, {"skipped", Value.bSkipped}};
}

MatchOutcome MatchOutcomeFromJson(const nlohmann::json& Json) {
    MatchOutcome M;
    M.Confidence = MatchConfidenceFromName(Str(Json, "confidence", 16));
    M.VideoId = Str(Json, "video_id", 11);
    if (!IsValidVideoId(M.VideoId)) {
        M.VideoId.clear();
    }
    if (Json.is_object()) {
        if (const auto It = Json.find("score"); It != Json.end() && It->is_number()) {
            M.Score = std::clamp(It->get<double>(), 0.0, 1.0);
        }
        if (const auto It = Json.find("candidates"); It != Json.end() && It->is_array()) {
            for (const nlohmann::json& C : *It) {
                if (M.Candidates.size() >= 5) {
                    break;
                }
                MatchCandidate Read = MatchCandidateFromJson(C);
                if (!Read.VideoId.empty()) {
                    M.Candidates.push_back(std::move(Read));
                }
            }
        }
    }
    M.bUserChosen = Bool(Json, "user_chosen");
    M.bSkipped = Bool(Json, "skipped");
    if (M.Confidence == MatchConfidence::Matched && M.VideoId.empty()) {
        M.Confidence = MatchConfidence::Pending; // a hand-edited file can't claim a match without an id
    }
    return M;
}

} // namespace unsignedhx
