#include "engine/Public/Diagnostics/BundleRedactor.h"

#include <algorithm>
#include <array>
#include <utility>

#include "engine/Public/Core/Logger.h"

namespace unsignedhx {

namespace {
    char Lower(const char Character) {
        return (Character >= 'A' && Character <= 'Z') ? static_cast<char>(Character - 'A' + 'a') : Character;
    }

    bool IsAlnum(const char Character) {
        return (Character >= 'A' && Character <= 'Z') || (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9');
    }

    /** Characters of a key, header name or token word. */
    bool IsWordChar(const char Character) {
        return IsAlnum(Character) || Character == '_' || Character == '-';
    }

    bool IsSpace(const char Character) {
        return Character == ' ' || Character == '\t';
    }

    bool IsLineEnd(const char Character) {
        return Character == '\r' || Character == '\n';
    }

    /** Case-insensitive (ASCII) comparison of Text at Position with a lower-case Needle. */
    bool MatchesAt(const std::string_view Text, const std::size_t Position, const std::string_view LowerNeedle) {
        if (Position + LowerNeedle.size() > Text.size()) {
            return false;
        }
        for (std::size_t Index = 0; Index < LowerNeedle.size(); ++Index) {
            if (Lower(Text[Position + Index]) != LowerNeedle[Index]) {
                return false;
            }
        }
        return true;
    }

    std::string LowerCopy(const std::string_view Text) {
        std::string Out(Text);
        std::ranges::transform(Out, Out.begin(), Lower);
        return Out;
    }

    /** Key names (lower case) whose value is a credential or an identifier. */
    bool IsSecretKey(const std::string_view LowerWord) {
        static constexpr std::array<std::string_view, 30> Keys = {
            "cookie",          "cookies",        "set-cookie",      "authorization",   "proxy-authorization", "x-goog-visitor-id",
            "x-youtube-identity-token", "visitordata", "visitor_data", "visitorid",     "sapisid",             "apisid",
            "sid",             "hsid",           "ssid",            "login_info",      "access_token",        "refresh_token",
            "id_token",        "token",          "potoken",         "po_token",        "pot",                 "datasyncid",
            "datasync_id",     "delegated_session_id", "session_token", "identity_token", "client_secret",     "password"};
        if (LowerWord.starts_with("__secure-") || LowerWord.starts_with("__host-")) {
            return true;
        }
        return std::ranges::find(Keys, LowerWord) != Keys.end();
    }

    /** Auth schemes followed by a credential (`Authorization: SAPISIDHASH 123_abc`). */
    bool IsAuthScheme(const std::string_view LowerWord) {
        return LowerWord == "bearer" || LowerWord == "sapisidhash" || LowerWord == "sapisid1phash" || LowerWord == "sapisid3phash";
    }

    /** A byte range to replace with "<redacted>". */
    struct Mask {
        std::size_t Begin;
        std::size_t End;
    };

    /**
     * Credential rules, one pass over the words of Text. Keys may be quoted (JSON), followed
     * by ':' (header or JSON) or '=' (query string, cookie pair).
     */
    std::vector<Mask> FindCredentials(const std::string_view Text) {
        std::vector<Mask> Masks;
        std::size_t Cursor = 0;
        while (Cursor < Text.size()) {
            if (!IsWordChar(Text[Cursor])) {
                ++Cursor;
                continue;
            }
            const std::size_t WordBegin = Cursor;
            while (Cursor < Text.size() && IsWordChar(Text[Cursor])) {
                ++Cursor;
            }
            const std::size_t WordEnd = Cursor;
            const std::string LowerWord = LowerCopy(Text.substr(WordBegin, WordEnd - WordBegin));

            // Token shapes: ya29.<...> (OAuth access token), 1//<20+ chars> (refresh token).
            if (LowerWord == "ya29" && WordEnd < Text.size() && Text[WordEnd] == '.') {
                std::size_t End = WordEnd;
                while (End < Text.size() && (IsWordChar(Text[End]) || Text[End] == '.')) {
                    ++End;
                }
                Masks.push_back({WordBegin, End});
                Cursor = End;
                continue;
            }
            if (LowerWord == "1" && Text.substr(WordEnd).starts_with("//")) {
                std::size_t End = WordEnd + 2;
                while (End < Text.size() && IsWordChar(Text[End])) {
                    ++End;
                }
                if (End - WordEnd - 2 >= 20) {
                    Masks.push_back({WordBegin, End});
                    Cursor = End;
                    continue;
                }
            }
            if (IsAuthScheme(LowerWord)) {
                std::size_t Begin = WordEnd;
                while (Begin < Text.size() && IsSpace(Text[Begin])) {
                    ++Begin;
                }
                std::size_t End = Begin;
                while (End < Text.size() && !IsSpace(Text[End]) && !IsLineEnd(Text[End]) && Text[End] != '"' && Text[End] != '\'') {
                    ++End;
                }
                if (End > Begin && Begin > WordEnd) {
                    Masks.push_back({Begin, End});
                    Cursor = End;
                }
                continue;
            }
            if (!IsSecretKey(LowerWord)) {
                continue;
            }
            const bool bQuotedKey = WordBegin > 0 && (Text[WordBegin - 1] == '"' || Text[WordBegin - 1] == '\'');
            std::size_t Position = WordEnd;
            if (Position < Text.size() && (Text[Position] == '"' || Text[Position] == '\'')) {
                ++Position;
            }
            while (Position < Text.size() && IsSpace(Text[Position])) {
                ++Position;
            }
            if (Position >= Text.size() || (Text[Position] != ':' && Text[Position] != '=')) {
                continue; // a word that only looks like a key ("the cookie jar")
            }
            const char Separator = Text[Position++];
            while (Position < Text.size() && IsSpace(Text[Position])) {
                ++Position;
            }
            if (Position >= Text.size()) {
                continue;
            }
            std::size_t Begin = Position;
            std::size_t End = Position;
            if (Text[Position] == '"' || Text[Position] == '\'' || (Text[Position] == '\\' && Position + 1 < Text.size() && Text[Position + 1] == '"')) {
                // Quoted value (also \"...\" inside a logged JSON string): runs to the matching
                // unescaped quote, so an escaped quote inside can't end it early.
                const bool bEscapedQuote = Text[Position] == '\\';
                const char Quote = bEscapedQuote ? '"' : Text[Position];
                Begin = Position + (bEscapedQuote ? 2 : 1);
                End = Begin;
                while (End < Text.size() && !IsLineEnd(Text[End])) {
                    if (bEscapedQuote && Text[End] == '\\' && End + 1 < Text.size() && Text[End + 1] == '"') {
                        break;
                    }
                    if (!bEscapedQuote && Text[End] == Quote) {
                        break;
                    }
                    End += (Text[End] == '\\' && !bEscapedQuote) ? 2 : 1;
                }
                End = std::min(End, Text.size());
            } else if (Separator == ':' && !bQuotedKey) {
                // Header style: the whole rest of the line (cookie headers hold many pairs).
                while (End < Text.size() && !IsLineEnd(Text[End])) {
                    ++End;
                }
            } else {
                // JSON number/literal or query/cookie value.
                while (End < Text.size() && !IsSpace(Text[End]) && !IsLineEnd(Text[End]) && Text[End] != '&' && Text[End] != ';' &&
                       Text[End] != ',' && Text[End] != '"' && Text[End] != '\'' && Text[End] != '}' && Text[End] != ']') {
                    ++End;
                }
            }
            if (End > Begin) {
                Masks.push_back({Begin, End});
                Cursor = std::max(Cursor, End);
            }
        }
        return Masks;
    }

    std::string ApplyMasks(const std::string_view Text, std::vector<Mask> Masks) {
        if (Masks.empty()) {
            return std::string(Text);
        }
        std::ranges::sort(Masks, [](const Mask& A, const Mask& B) { return A.Begin < B.Begin; });
        std::string Out;
        Out.reserve(Text.size());
        std::size_t Written = 0;
        for (const Mask& Range : Masks) {
            if (Range.End <= Written) {
                continue;
            }
            const std::size_t Begin = std::max(Range.Begin, Written);
            Out.append(Text.substr(Written, Begin - Written));
            if (Begin == Range.Begin) {
                Out.append("<redacted>");
            }
            Written = Range.End;
        }
        Out.append(Text.substr(std::min(Written, Text.size())));
        return Out;
    }

    bool IsEmailLocalChar(const char Character) {
        return IsAlnum(Character) || Character == '.' || Character == '_' || Character == '%' || Character == '+' || Character == '-';
    }

    bool IsDomainChar(const char Character) {
        return IsAlnum(Character) || Character == '-' || Character == '.';
    }

    /** name@domain.tld → <email>. Each '@' looks back over its own local part only. */
    std::string ReplaceEmails(const std::string_view Text) {
        std::string Out;
        Out.reserve(Text.size());
        std::size_t Written = 0;
        for (std::size_t At = Text.find('@'); At != std::string_view::npos; At = Text.find('@', At + 1)) {
            if (At < Written) {
                continue;
            }
            std::size_t LocalBegin = At;
            while (LocalBegin > Written && IsEmailLocalChar(Text[LocalBegin - 1])) {
                --LocalBegin;
            }
            std::size_t DomainEnd = At + 1;
            while (DomainEnd < Text.size() && IsDomainChar(Text[DomainEnd])) {
                ++DomainEnd;
            }
            while (DomainEnd > At + 1 && Text[DomainEnd - 1] == '.') {
                --DomainEnd; // a sentence-ending dot isn't part of the domain
            }
            const std::string_view Domain = Text.substr(At + 1, DomainEnd - At - 1);
            const std::size_t LastDot = Domain.rfind('.');
            const bool bTld = LastDot != std::string_view::npos && LastDot > 0 && Domain.size() - LastDot - 1 >= 2 &&
                              std::ranges::all_of(Domain.substr(LastDot + 1), [](char C) { return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'); });
            if (LocalBegin == At || !bTld) {
                continue;
            }
            Out.append(Text.substr(Written, LocalBegin - Written));
            Out.append("<email>");
            Written = DomainEnd;
            At = DomainEnd - 1;
        }
        Out.append(Text.substr(Written));
        return Out;
    }

    /**
     * Replaces every case-insensitive occurrence of Needle (lower case) with Replacement.
     * @param bWholeWord Only where it isn't glued to letters or digits on either side.
     */
    std::string ReplaceNoCase(const std::string_view Text, const std::string_view LowerNeedle, const std::string_view Replacement, const bool bWholeWord) {
        if (LowerNeedle.empty() || Text.size() < LowerNeedle.size()) {
            return std::string(Text);
        }
        std::string Out;
        Out.reserve(Text.size());
        std::size_t Written = 0;
        const char First = LowerNeedle.front();
        for (std::size_t Position = 0; Position + LowerNeedle.size() <= Text.size();) {
            if (Lower(Text[Position]) != First || !MatchesAt(Text, Position, LowerNeedle)) {
                ++Position;
                continue;
            }
            const std::size_t End = Position + LowerNeedle.size();
            // Word boundaries are judged on the needle's own edges ("@handle" starts with '@').
            const bool bLeftOk = !bWholeWord || !IsAlnum(LowerNeedle.front()) || Position == 0 || !IsAlnum(Text[Position - 1]);
            const bool bRightOk = !bWholeWord || !IsAlnum(LowerNeedle.back()) || End == Text.size() || !IsAlnum(Text[End]);
            if (!bLeftOk || !bRightOk) {
                ++Position;
                continue;
            }
            Out.append(Text.substr(Written, Position - Written));
            Out.append(Replacement);
            Written = End;
            Position = End;
        }
        Out.append(Text.substr(Written));
        return Out;
    }

    /**
     * Any `X:\Users\<name>` (or with '/' or JSON-escaped '\\') → %USERPROFILE%, for paths of
     * other profiles or when the profile folder wasn't known.
     */
    std::string ReplaceGenericProfiles(const std::string_view Text) {
        std::string Out;
        Out.reserve(Text.size());
        std::size_t Written = 0;
        for (std::size_t Colon = Text.find(':'); Colon != std::string_view::npos; Colon = Text.find(':', Colon + 1)) {
            if (Colon == 0 || Colon - 1 < Written) {
                continue;
            }
            const char Drive = Text[Colon - 1];
            if (!((Drive >= 'A' && Drive <= 'Z') || (Drive >= 'a' && Drive <= 'z')) || (Colon >= 2 && IsAlnum(Text[Colon - 2]))) {
                continue;
            }
            std::size_t Position = Colon + 1;
            const auto SkipSeparators = [&] {
                const std::size_t Start = Position;
                while (Position < Text.size() && (Text[Position] == '\\' || Text[Position] == '/')) {
                    ++Position;
                }
                return Position > Start;
            };
            if (!SkipSeparators() || !MatchesAt(Text, Position, "users")) {
                continue;
            }
            Position += 5;
            if (!SkipSeparators()) {
                continue;
            }
            const std::size_t NameBegin = Position;
            while (Position < Text.size() && Text[Position] != '\\' && Text[Position] != '/' && Text[Position] != '"' && Text[Position] != '\'' &&
                   !IsLineEnd(Text[Position]) && Text[Position] != '\t' && Text[Position] != ';' && Text[Position] != ',') {
                ++Position;
            }
            if (Position == NameBegin || Text.substr(NameBegin, Position - NameBegin) == "%USERPROFILE%") {
                continue;
            }
            Out.append(Text.substr(Written, Colon - 1 - Written));
            Out.append("%USERPROFILE%");
            Written = Position;
            Colon = Position - 1;
        }
        Out.append(Text.substr(Written));
        return Out;
    }

    /**
     * Android's per-user folders: `/data/user/<n>/<package>` and `/data/data/<package>` (app
     * data, which names the user and the package) → `<app-data>`, `/storage/emulated/<n>` (the
     * user's shared storage) → `<shared-storage>`. Whatever follows stays: it is our own layout.
     */
    std::string ReplaceAndroidUserPaths(const std::string_view Text) {
        struct Prefix {
            std::string_view Text;
            /** Path segments after the prefix that belong to the masked part. */
            int Segments;
            std::string_view Replacement;
        };
        static constexpr Prefix Prefixes[] = {
            {"/data/user/", 2, "<app-data>"},
            {"/data/data/", 1, "<app-data>"},
            {"/storage/emulated/", 1, "<shared-storage>"},
        };
        const auto IsSegmentChar = [](const char C) { return IsAlnum(C) || C == '.' || C == '_' || C == '-'; };
        std::string Out;
        Out.reserve(Text.size());
        std::size_t Position = 0;
        while (Position < Text.size()) {
            bool bMasked = false;
            for (const Prefix& Candidate : Prefixes) {
                if (!Text.substr(Position).starts_with(Candidate.Text)) {
                    continue;
                }
                std::size_t End = Position + Candidate.Text.size();
                int Segments = 0;
                while (Segments < Candidate.Segments) {
                    const std::size_t Begin = End;
                    while (End < Text.size() && IsSegmentChar(Text[End])) {
                        ++End;
                    }
                    if (End == Begin) {
                        break;
                    }
                    if (++Segments < Candidate.Segments) {
                        if (End >= Text.size() || Text[End] != '/') {
                            break;
                        }
                        ++End;
                    }
                }
                if (Segments == 0) {
                    continue;
                }
                Out.append(Candidate.Replacement);
                Position = End;
                bMasked = true;
                break;
            }
            if (!bMasked) {
                Out.push_back(Text[Position++]);
            }
        }
        return Out;
    }
} // namespace

BundleRedactor::BundleRedactor(Context InContext) {
    const auto Trim = [](std::string Value) {
        const std::size_t Begin = Value.find_first_not_of(" \t\r\n");
        const std::size_t End = Value.find_last_not_of(" \t\r\n");
        return Begin == std::string::npos ? std::string() : Value.substr(Begin, End - Begin + 1);
    };
    for (std::string Identifier : InContext.AccountIdentifiers) {
        Identifier = Trim(std::move(Identifier));
        const std::string Bare = Identifier.starts_with('@') ? Identifier.substr(1) : Identifier;
        for (const std::string& Form : {Identifier, Bare, std::string("@") + Bare}) {
            if (Form.size() >= 3 && std::ranges::find(Identifiers, LowerCopy(Form)) == Identifiers.end()) {
                Identifiers.push_back(LowerCopy(Form));
            }
        }
    }
    // Longest first, so "@name" goes before "name" and leaves no stray '@'.
    std::ranges::sort(Identifiers, [](const std::string& A, const std::string& B) { return A.size() > B.size(); });

    std::string Profile = Trim(InContext.UserProfileDir);
    while (!Profile.empty() && (Profile.back() == '\\' || Profile.back() == '/')) {
        Profile.pop_back();
    }
    if (Profile.size() >= 3) {
        std::string Forward = Profile;
        std::ranges::replace(Forward, '\\', '/');
        std::string Escaped;
        for (const char Character : Profile) {
            Escaped += Character == '\\' ? std::string("\\\\") : std::string(1, Character);
        }
        for (const std::string& Spelling : {Escaped, Profile, Forward}) {
            if (std::ranges::find(ProfileSpellings, LowerCopy(Spelling)) == ProfileSpellings.end()) {
                ProfileSpellings.push_back(LowerCopy(Spelling));
            }
        }
        std::ranges::sort(ProfileSpellings, [](const std::string& A, const std::string& B) { return A.size() > B.size(); });
    }
}

std::string BundleRedactor::Redact(const std::string_view Text) const {
    std::string Out = Logger::Redact(Text);
    Out = ApplyMasks(Out, FindCredentials(Out));
    Out = ReplaceEmails(Out);
    for (const std::string& Spelling : ProfileSpellings) {
        Out = ReplaceNoCase(Out, Spelling, "%USERPROFILE%", false);
    }
    Out = ReplaceGenericProfiles(Out);
    Out = ReplaceAndroidUserPaths(Out);
    for (const std::string& Identifier : Identifiers) {
        Out = ReplaceNoCase(Out, Identifier, "<account>", true);
    }
    return Out;
}

} // namespace unsignedhx
