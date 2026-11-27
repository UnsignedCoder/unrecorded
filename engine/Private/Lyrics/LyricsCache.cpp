#include "engine/Public/Lyrics/LyricsCache.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Private/Lyrics/LyricsText.h"
#include "engine/Public/Core/AtomicFile.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SafeFs.h"
#include "engine/Public/Crypto/Hash.h"
#include "engine/Public/Lyrics/LrcParser.h"

namespace unsignedhx::Lyrics {

namespace {
    using nlohmann::json;

    /** Bumped when the file layout changes; other versions are misses. */
    constexpr int FormatVersion = 1;

    const char* OriginName(const Source Origin) {
        switch (Origin) {
            case Source::YtmTimed: return "ytm-timed";
            case Source::Lrclib: return "lrclib";
            case Source::YtmPlain: return "ytm-plain";
        }
        return "ytm-plain";
    }

    std::optional<Source> OriginFromName(const std::string_view Name) {
        if (Name == "ytm-timed") { return Source::YtmTimed; }
        if (Name == "lrclib") { return Source::Lrclib; }
        if (Name == "ytm-plain") { return Source::YtmPlain; }
        return std::nullopt;
    }

    /** A time field: an integer, clamped into 0..MaxTimeMs. */
    std::optional<std::int64_t> TimeField(const json& Value) {
        if (Value.is_number_unsigned()) {
            return static_cast<std::int64_t>(std::min<std::uint64_t>(Value.get<std::uint64_t>(), static_cast<std::uint64_t>(Limits::MaxTimeMs)));
        }
        if (Value.is_number_integer()) {
            return std::clamp<std::int64_t>(Value.get<std::int64_t>(), 0, Limits::MaxTimeMs);
        }
        return std::nullopt;
    }

    bool ReadFile(const std::filesystem::path& Path, std::string& Out) {
        std::error_code Ec;
        const auto Size = std::filesystem::file_size(Path, Ec);
        if (Ec || Size > LyricsCache::MaxFileBytes) {
            return false;
        }
        std::ifstream File(Path, std::ios::binary);
        if (!File) {
            return false;
        }
        Out.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
        return true;
    }
} // namespace

LyricsCache::LyricsCache(std::filesystem::path InDirectory, ClockFn InNow) : Directory(std::move(InDirectory)), Now(std::move(InNow)) {}

std::int64_t LyricsCache::NowUnix() const {
    if (Now) {
        return Now();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool LyricsCache::IsValidVideoId(const std::string& VideoId) {
    return VideoId.size() == 11 && VideoId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
}

std::string LyricsCache::FileNameFor(const std::string& VideoId) {
    if (!IsValidVideoId(VideoId)) {
        return {};
    }
    return Hash::ToHex(Hash::Sha256("unrecorded.lyrics.v1:" + VideoId)) + ".json";
}

std::string LyricsCache::Serialise(const std::string& VideoId, const std::optional<Document>& Doc, const std::int64_t StoredAtUnix) {
    json Out = {{"v", FormatVersion}, {"id", VideoId}, {"at", StoredAtUnix}, {"negative", !Doc.has_value()}};
    if (Doc) {
        json Lines = json::array();
        for (const Line& L : Doc->Lines) {
            json Words = json::array();
            for (const Word& W : L.Words) {
                Words.push_back(json::array({W.StartMs, W.EndMs, W.Text}));
            }
            Lines.push_back({{"s", L.StartMs}, {"e", L.EndMs}, {"t", L.Text}, {"v", L.Verse}, {"w", std::move(Words)}});
        }
        Out["doc"] = {{"synced", Doc->bSynced}, {"origin", OriginName(Doc->Origin)}, {"attribution", Doc->Attribution}, {"lines", std::move(Lines)}};
    }
    // Text was sanitised on the way in, but replace rather than throw if anything slipped through.
    return Out.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::optional<LyricsCache::Entry> LyricsCache::Deserialise(const std::string_view Text, const std::string& ExpectedVideoId) {
    Result<json> Parsed = ParseJson(Text, JsonLimits{.MaxDepth = 8, .MaxBytes = MaxFileBytes});
    if (!Parsed || !Parsed->is_object()) {
        return std::nullopt;
    }
    const json& Root = *Parsed;
    const auto Version = Root.find("v");
    const auto Id = Root.find("id");
    const auto At = Root.find("at");
    const auto Negative = Root.find("negative");
    if (Version == Root.end() || !Version->is_number_integer() || Version->get<std::int64_t>() != FormatVersion || Id == Root.end() || !Id->is_string() ||
        Id->get_ref<const std::string&>() != ExpectedVideoId || At == Root.end() || !At->is_number_integer() || Negative == Root.end() || !Negative->is_boolean()) {
        return std::nullopt;
    }
    Entry Out;
    Out.StoredAtUnix = At->get<std::int64_t>();
    if (Negative->get<bool>()) {
        return Out;
    }
    const auto DocIt = Root.find("doc");
    if (DocIt == Root.end() || !DocIt->is_object()) {
        return std::nullopt;
    }
    const json& D = *DocIt;
    const auto Synced = D.find("synced");
    const auto Origin = D.find("origin");
    const auto Attribution = D.find("attribution");
    const auto Lines = D.find("lines");
    if (Synced == D.end() || !Synced->is_boolean() || Origin == D.end() || !Origin->is_string() || Attribution == D.end() || !Attribution->is_string() ||
        Lines == D.end() || !Lines->is_array() || Lines->size() > Limits::MaxLines) {
        return std::nullopt;
    }
    const std::optional<Source> Src = OriginFromName(Origin->get_ref<const std::string&>());
    if (!Src) {
        return std::nullopt;
    }
    Document Doc;
    Doc.VideoId = ExpectedVideoId;
    Doc.bSynced = Synced->get<bool>();
    Doc.Origin = *Src;
    Doc.Attribution = Detail::SanitizeText(Attribution->get_ref<const std::string&>(), 200);
    std::int64_t PreviousStart = 0;
    int PreviousVerse = 0;
    for (const json& L : *Lines) {
        if (!L.is_object()) {
            return std::nullopt;
        }
        const auto S = L.find("s");
        const auto E = L.find("e");
        const auto T = L.find("t");
        const auto V = L.find("v");
        const auto W = L.find("w");
        if (S == L.end() || E == L.end() || T == L.end() || !T->is_string() || V == L.end() || !V->is_number_integer() || W == L.end() || !W->is_array() ||
            W->size() > Limits::MaxWordsPerLine) {
            return std::nullopt;
        }
        const std::optional<std::int64_t> Start = TimeField(*S);
        const std::optional<std::int64_t> End = TimeField(*E);
        const std::int64_t VerseValue = V->get<std::int64_t>();
        // Same invariants the parsers guarantee: sorted starts, end after start, rising verses.
        if (!Start || !End || *End < *Start || *Start < PreviousStart || VerseValue < PreviousVerse || VerseValue > static_cast<std::int64_t>(Limits::MaxLines)) {
            return std::nullopt;
        }
        Line Row;
        Row.StartMs = *Start;
        Row.EndMs = *End;
        Row.Text = Detail::SanitizeText(T->get_ref<const std::string&>(), Limits::MaxLineBytes);
        Row.Verse = static_cast<int>(VerseValue);
        for (const json& Wd : *W) {
            if (!Wd.is_array() || Wd.size() != 3 || !Wd[2].is_string()) {
                return std::nullopt;
            }
            const std::optional<std::int64_t> WStart = TimeField(Wd[0]);
            const std::optional<std::int64_t> WEnd = TimeField(Wd[1]);
            if (!WStart || !WEnd || *WStart < Row.StartMs || *WEnd < *WStart || *WEnd > Row.EndMs) {
                return std::nullopt;
            }
            Row.Words.push_back(Word{.StartMs = *WStart, .EndMs = *WEnd, .Text = Detail::SanitizeText(Wd[2].get_ref<const std::string&>(), Limits::MaxLineBytes)});
        }
        if (!Row.Words.empty()) {
            Doc.bWordTimed = true;
        }
        PreviousStart = Row.StartMs;
        PreviousVerse = Row.Verse;
        Doc.Lines.push_back(std::move(Row));
    }
    if (Doc.Lines.empty()) {
        return std::nullopt;
    }
    Out.Doc = std::move(Doc);
    return Out;
}

Result<std::optional<LyricsCache::Entry>> LyricsCache::Load(const std::string& VideoId) {
    const std::string Name = FileNameFor(VideoId);
    if (Name.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    std::scoped_lock Lock(Mutex);
    const std::filesystem::path Path = Directory / Name;
    std::error_code Ec;
    if (!std::filesystem::exists(Path, Ec)) {
        return std::optional<Entry>{};
    }
    std::string Text;
    std::optional<Entry> Hit;
    if (ReadFile(Path, Text)) {
        Hit = Deserialise(Text, VideoId);
    }
    if (!Hit) {
        YTM_LOG(LogCache, Warning, "lyrics cache entry unreadable; deleting it");
        std::filesystem::remove(Path, Ec);
        return std::optional<Entry>{};
    }
    const std::int64_t Ttl = !Hit->Doc ? NegativeTtlSeconds : Hit->Doc->bSynced ? SyncedTtlSeconds : PlainTtlSeconds;
    const std::int64_t Age = NowUnix() - Hit->StoredAtUnix;
    if (Age < 0 || Age > Ttl) {
        std::filesystem::remove(Path, Ec);
        return std::optional<Entry>{};
    }
    return Hit;
}

Result<void> LyricsCache::Store(const std::string& VideoId, const std::optional<Document>& Doc) {
    const std::string Name = FileNameFor(VideoId);
    if (Name.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    const std::string Text = Serialise(VideoId, Doc, NowUnix());
    if (Text.size() > MaxFileBytes) {
        return MakeError(ErrorCode::InvalidArgument, "lyrics too large to cache");
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::create_directories(Directory, Ec);
    if (Ec) {
        return MakeError(ErrorCode::IoError, "cannot create the lyrics cache folder");
    }
    return WriteFileAtomic(Directory / Name, std::span(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
}

Result<void> LyricsCache::Remove(const std::string& VideoId) {
    const std::string Name = FileNameFor(VideoId);
    if (Name.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "invalid video id");
    }
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    std::filesystem::remove(Directory / Name, Ec);
    return {};
}

std::size_t LyricsCache::Prune(const std::size_t MaxEntries) {
    std::scoped_lock Lock(Mutex);
    std::error_code Ec;
    // Deletes by name: never inside a junctioned folder (M0-10).
    if (!std::filesystem::is_directory(Directory, Ec) || !SafeFs::RefuseLinks(Directory)) {
        return 0;
    }
    struct Item {
        std::filesystem::path Path;
        std::filesystem::file_time_type Written;
    };
    std::vector<Item> Items;
    std::size_t Removed = 0;
    const auto Cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::seconds(SyncedTtlSeconds);
    for (auto It = std::filesystem::directory_iterator(Directory, Ec); !Ec && It != std::filesystem::directory_iterator(); It.increment(Ec)) {
        if (!It->is_regular_file(Ec)) {
            continue;
        }
        const std::filesystem::path& Path = It->path();
        // Leftover temp files from a crash, and anything older than the longest TTL.
        const auto Written = It->last_write_time(Ec);
        if (Path.extension() == ".tmp" || (!Ec && Written < Cutoff)) {
            std::error_code RemoveEc;
            Removed += std::filesystem::remove(Path, RemoveEc) ? 1 : 0;
            continue;
        }
        if (Path.extension() == ".json") {
            Items.push_back({Path, Written});
        }
    }
    if (Items.size() > MaxEntries) {
        std::sort(Items.begin(), Items.end(), [](const Item& A, const Item& B) { return A.Written < B.Written; });
        for (std::size_t I = 0; I < Items.size() - MaxEntries; ++I) {
            std::error_code RemoveEc;
            Removed += std::filesystem::remove(Items[I].Path, RemoveEc) ? 1 : 0;
        }
    }
    return Removed;
}

} // namespace unsignedhx::Lyrics
