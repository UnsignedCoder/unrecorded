#include "engine/Public/Migration/SpotifyExport.h"

#include <algorithm>
#include <fstream>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/FsNoThrow.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx::SpotifyExport {

namespace {
    constexpr std::size_t MaxSongsPerList = 20'000;
    constexpr std::size_t MaxPlaylists = 2'000;

    std::string FirstString(const nlohmann::json& J, std::initializer_list<const char*> Names, const std::size_t MaxBytes = 300) {
        if (!J.is_object()) {
            return {};
        }
        for (const char* Name : Names) {
            if (const auto It = J.find(Name); It != J.end() && It->is_string()) {
                return CleanText(It->get<std::string>(), MaxBytes);
            }
        }
        return {};
    }

    std::string LowerName(const std::filesystem::path& Path) {
        // A user's export folder can hold any file name; string() would throw on Windows.
        std::string Name = FsNoThrow::ToUtf8(Path.filename());
        std::ranges::transform(Name, Name.begin(), [](const unsigned char C) { return static_cast<char>(std::tolower(C)); });
        return Name;
    }

    bool IsExportFileName(const std::string& Lower) {
        if (Lower == "yourlibrary.json") {
            return true;
        }
        // Playlist1.json, Playlist12.json
        if (!Lower.starts_with("playlist") || !Lower.ends_with(".json")) {
            return false;
        }
        const std::string Middle = Lower.substr(8, Lower.size() - 8 - 5);
        return !Middle.empty() && Middle.size() <= 4 && std::ranges::all_of(Middle, [](const char C) { return C >= '0' && C <= '9'; });
    }

    Result<std::string> ReadBounded(const std::filesystem::path& Path) {
        std::error_code Ec;
        if (!std::filesystem::is_regular_file(Path, Ec)) {
            return MakeError(ErrorCode::NotFound, "not a file");
        }
        const std::uintmax_t Size = std::filesystem::file_size(Path, Ec);
        if (Ec || Size > MaxFileBytes) {
            return MakeError(ErrorCode::InvalidArgument, "file too large");
        }
        std::ifstream In(Path, std::ios::binary);
        if (!In) {
            return MakeError(ErrorCode::IoError, "file could not be read");
        }
        std::string Text(static_cast<std::size_t>(Size), '\0');
        In.read(Text.data(), static_cast<std::streamsize>(Size));
        Text.resize(static_cast<std::size_t>(In.gcount()));
        if (Text.size() >= 3 && static_cast<unsigned char>(Text[0]) == 0xEF && static_cast<unsigned char>(Text[1]) == 0xBB &&
            static_cast<unsigned char>(Text[2]) == 0xBF) {
            Text.erase(0, 3); // UTF-8 byte order mark
        }
        return Text;
    }
} // namespace

std::string IdFromUri(const std::string_view Uri, const std::string_view Kind) {
    const std::string Prefix = "spotify:" + std::string(Kind) + ":";
    if (!Uri.starts_with(Prefix)) {
        return {};
    }
    std::string Id(Uri.substr(Prefix.size()));
    return IsValidSpotifyId(Id) ? Id : std::string();
}

Result<void> ParseLibraryFile(const std::string_view Text, SourceLibrary& Into) {
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxFileBytes});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    if (!Doc->is_object() || !Doc->contains("tracks")) {
        return MakeError(ErrorCode::ParseError, "not a YourLibrary.json file");
    }
    if (const auto It = Doc->find("tracks"); It != Doc->end() && It->is_array()) {
        for (const nlohmann::json& Row : *It) {
            if (Into.Liked.size() >= MaxSongsPerList) {
                ++Into.SkippedRows;
                continue;
            }
            SourceTrack T;
            T.Title = FirstString(Row, {"track", "trackName", "title", "name"});
            const std::string Artist = FirstString(Row, {"artist", "artistName"});
            if (!Artist.empty()) {
                T.Artists.push_back(Artist);
            }
            T.Album = FirstString(Row, {"album", "albumName"});
            T.Id = IdFromUri(FirstString(Row, {"uri", "trackUri"}, 64), "track");
            if (T.Title.empty()) {
                ++Into.SkippedRows;
                continue;
            }
            Into.Liked.push_back(std::move(T));
        }
    }
    if (const auto It = Doc->find("albums"); It != Doc->end() && It->is_array()) {
        for (const nlohmann::json& Row : *It) {
            SourceAlbum A;
            A.Title = FirstString(Row, {"album", "albumName", "name"});
            const std::string Artist = FirstString(Row, {"artist", "artistName"});
            if (!Artist.empty()) {
                A.Artists.push_back(Artist);
            }
            A.Id = IdFromUri(FirstString(Row, {"uri"}, 64), "album");
            if (!A.Title.empty() && Into.Albums.size() < 5000) {
                Into.Albums.push_back(std::move(A));
            }
        }
    }
    if (const auto It = Doc->find("artists"); It != Doc->end() && It->is_array()) {
        for (const nlohmann::json& Row : *It) {
            SourceArtist A{IdFromUri(FirstString(Row, {"uri"}, 64), "artist"), FirstString(Row, {"name", "artist", "artistName"})};
            if (!A.Name.empty() && Into.Artists.size() < 5000) {
                Into.Artists.push_back(std::move(A));
            }
        }
    }
    return {};
}

Result<void> ParsePlaylistFile(const std::string_view Text, SourceLibrary& Into) {
    Result<nlohmann::json> Doc = ParseJson(Text, JsonLimits{.MaxDepth = 16, .MaxBytes = MaxFileBytes});
    if (!Doc) {
        return std::unexpected(Doc.error());
    }
    const auto Lists = Doc->is_object() ? Doc->find("playlists") : Doc->end();
    if (!Doc->is_object() || Lists == Doc->end() || !Lists->is_array()) {
        return MakeError(ErrorCode::ParseError, "not a Playlist*.json file");
    }
    for (const nlohmann::json& P : *Lists) {
        if (Into.Playlists.size() >= MaxPlaylists) {
            break;
        }
        SourcePlaylist Pl;
        Pl.Name = FirstString(P, {"name"}, 200);
        Pl.Description = FirstString(P, {"description"}, 300);
        if (Pl.Name.empty()) {
            Pl.Name = "Untitled playlist";
        }
        if (const auto Items = P.is_object() ? P.find("items") : P.end(); P.is_object() && Items != P.end() && Items->is_array()) {
            for (const nlohmann::json& Item : *Items) {
                const auto TrackIt = Item.is_object() ? Item.find("track") : Item.end();
                if (!Item.is_object() || TrackIt == Item.end() || !TrackIt->is_object() || Pl.Tracks.size() >= MaxSongsPerList) {
                    ++Into.SkippedRows; // an episode, audiobook or local track (track is null), or the cap
                    continue;
                }
                SourceTrack T;
                T.Title = FirstString(*TrackIt, {"trackName", "track", "title", "name"});
                const std::string Artist = FirstString(*TrackIt, {"artistName", "artist"});
                if (!Artist.empty()) {
                    T.Artists.push_back(Artist);
                }
                T.Album = FirstString(*TrackIt, {"albumName", "album"});
                T.Id = IdFromUri(FirstString(*TrackIt, {"trackUri", "uri"}, 64), "track");
                if (T.Title.empty()) {
                    ++Into.SkippedRows;
                    continue;
                }
                Pl.Tracks.push_back(std::move(T));
            }
        }
        Pl.TotalItems = static_cast<int>(Pl.Tracks.size());
        Into.Playlists.push_back(std::move(Pl));
    }
    return {};
}

Result<SourceLibrary> Import(const std::vector<std::filesystem::path>& FilesOrFolder) {
    std::vector<std::filesystem::path> Files;
    for (const std::filesystem::path& Picked : FilesOrFolder) {
        std::error_code Ec;
        if (std::filesystem::is_directory(Picked, Ec)) {
            FsNoThrow::ForEachEntry(
                Picked,
                [&](const std::filesystem::directory_entry& Entry) {
                    if (Files.size() >= MaxFiles) {
                        return false;
                    }
                    if (IsExportFileName(LowerName(Entry.path()))) {
                        Files.push_back(Entry.path());
                    }
                    return true;
                },
                std::filesystem::directory_options::skip_permission_denied);
        } else if (Files.size() < MaxFiles && IsExportFileName(LowerName(Picked))) {
            Files.push_back(Picked);
        }
    }
    std::ranges::sort(Files);
    SourceLibrary Library;
    Library.Origin = SourceOrigin::SpotifyExport;
    bool bAny = false;
    for (const std::filesystem::path& File : Files) {
        Result<std::string> Text = ReadBounded(File);
        if (!Text) {
            YTM_LOG(LogMigration, Warning, "Spotify export: a file was skipped ({})", Text.error().Message);
            continue;
        }
        const bool bLibrary = LowerName(File) == "yourlibrary.json";
        Result<void> Parsed = bLibrary ? ParseLibraryFile(*Text, Library) : ParsePlaylistFile(*Text, Library);
        if (!Parsed) {
            YTM_LOG(LogMigration, Warning, "Spotify export: a file had an unexpected shape and was skipped");
            continue;
        }
        bAny = true;
    }
    if (!bAny) {
        return MakeError(ErrorCode::NotFound, "no YourLibrary.json or Playlist*.json was found there");
    }
    YTM_LOG(LogMigration, Info, "Spotify export read: {} liked, {} playlists, {} albums, {} artists, {} rows skipped", Library.Liked.size(), Library.Playlists.size(),
            Library.Albums.size(), Library.Artists.size(), Library.SkippedRows);
    return Library;
}

} // namespace unsignedhx::SpotifyExport
