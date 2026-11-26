#pragma once
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/SchemaValidator.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Model/Models.h"

/**
 * @brief Structural checks shared by the recorded-fixture tests and the LIVE_ parser smoke tests:
 *        well-formed ids and schema validation, never catalogue content (which changes daily).
 */
namespace unsignedhx::ParserCheck {
    /** @brief True for an 11-character YouTube video id. */
    inline bool IsVideoId(const std::string& Id) {
        return Id.size() == 11 && Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string::npos;
    }

    /** @brief True for a browse id with one of the given prefixes and a sane alphabet and length. */
    inline bool IsBrowseId(const std::string& Id, std::initializer_list<const char*> Prefixes) {
        if (Id.size() < 4 || Id.size() > 128 || Id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
            return false;
        }
        for (const char* Prefix : Prefixes) {
            if (Id.starts_with(Prefix)) {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Validates tracks and cards against the embedded metadata schema (2.1.2) by wrapping
     *        them in a library snapshot, the shape `metadata.json` stores.
     * @return Empty string when valid, otherwise the validator's message.
     */
    inline std::string SchemaErrors(const std::vector<Track>& Tracks, const std::vector<Card>& Cards = {}) {
        static const Result<SchemaValidator> Validator = SchemaValidator::Create(GetMetadataSchema());
        if (!Validator) {
            return Validator.error().ToString();
        }
        LibrarySnapshot Snapshot;
        Snapshot.Playlists.push_back(Playlist{.Id = "PLcheck", .Title = "check", .TrackCount = static_cast<int>(Tracks.size()), .Tracks = Tracks});
        Snapshot.Albums = Cards;
        const Result<void> Valid = Validator->Validate(Snapshot.ToJson());
        return Valid ? std::string() : Valid.error().ToString();
    }

    /** @brief Every track in a shelf page, flattened. */
    inline std::vector<Track> AllTracks(const ShelfPage& Page) {
        std::vector<Track> Out;
        for (const Shelf& S : Page.Shelves) {
            Out.insert(Out.end(), S.Tracks.begin(), S.Tracks.end());
        }
        return Out;
    }

    /** @brief Every card in a shelf page, flattened. */
    inline std::vector<Card> AllCards(const ShelfPage& Page) {
        std::vector<Card> Out;
        for (const Shelf& S : Page.Shelves) {
            Out.insert(Out.end(), S.Cards.begin(), S.Cards.end());
        }
        return Out;
    }

    /** @brief Asserts the structure every parsed track must have (non-fatal, so all problems show). */
    inline void ExpectWellFormed(const std::vector<Track>& Tracks) {
        for (const Track& T : Tracks) {
            EXPECT_TRUE(IsVideoId(T.VideoId)) << "video id '" << T.VideoId << "'";
            EXPECT_FALSE(T.Title.empty()) << T.VideoId;
            for (const ArtistRef& A : T.Artists) {
                EXPECT_FALSE(A.Name.empty()) << T.VideoId;
            }
        }
        EXPECT_EQ(SchemaErrors(Tracks), "");
    }

    /** @brief Asserts every card has a title and something to open. */
    inline void ExpectWellFormed(const std::vector<Card>& Cards) {
        for (const Card& C : Cards) {
            EXPECT_FALSE(C.Title.empty());
            EXPECT_TRUE(!C.BrowseId.empty() || !C.VideoId.empty() || !C.PlaylistId.empty()) << C.Title;
            if (!C.VideoId.empty()) {
                EXPECT_TRUE(IsVideoId(C.VideoId)) << C.Title;
            }
        }
        EXPECT_EQ(SchemaErrors({}, Cards), "");
    }
} // namespace unsignedhx::ParserCheck
