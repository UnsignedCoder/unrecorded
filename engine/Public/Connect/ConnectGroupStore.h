#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /** @brief This device's Connect group, as kept on disk. */
    struct ConnectGroupRecord {
        /** The 32-byte group secret (wipe after use). */
        std::array<std::uint8_t, 32> Secret{};
        /** The server the group lives on (groups are per server: they exist in its memory). */
        std::string ServerUrl;

        /** Wipes the secret. */
        void Wipe();
    };

    /**
     * @brief Keeps the group secret at rest (CONNECT.md "Storage"): `<Data>/connect-group.bin`, a
     *        DPAPI blob (user-bound, app-specific entropy) of a small JSON document, like `jam-key.bin`.
     *
     * The secret never goes to the UI, a log or a URL; the server only ever sees the token derived
     * from it. Deleting the file ("Leave this group") is how a device forgets its group.
     *
     * @note Stateless; safe from any thread (callers serialise writes: the Connect thread).
     */
    namespace ConnectGroupStore {
        /** @brief `<Data>/connect-group.bin`. */
        std::filesystem::path DefaultFile();
        /**
         * @brief Loads the group.
         * @return nullopt when there is none; CryptoError when the file can't be decrypted (another
         *         user, tampered): the caller treats that as no group and does NOT delete it silently.
         */
        Result<std::optional<ConnectGroupRecord>> Load(const std::filesystem::path& File);
        /** @brief Writes the group (atomically). */
        Result<void> Save(const std::filesystem::path& File, const ConnectGroupRecord& Record);
        /** @brief Forgets the group. */
        Result<void> Remove(const std::filesystem::path& File);
    } // namespace ConnectGroupStore
} // namespace unsignedhx
