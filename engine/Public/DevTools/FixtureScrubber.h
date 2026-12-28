#pragma once
#include <set>
#include <string>

#include <nlohmann/json_fwd.hpp>

namespace unsignedhx {
    /**
     * @brief Removes personal data and secrets from recorded InnerTube responses so they can be committed as test fixtures.
     *
     * Three passes:
     * 1. **Identity keys:** values of keys that always carry personal or session data
     *    (accountName, channelHandle, email, visitorData, datasyncId, ...) become
     *    stable placeholders, and so does a `channelId` or `browseId` inside an object
     *    that describes the account itself (`activeAccountHeaderRenderer`, `accountItem`):
     *    there it is the user's own channel. Elsewhere channel ids are public catalogue
     *    data (artists) and are kept. The account photo becomes a placeholder URL.
     * 2. **Discovered identity strings:** every string equal to, or containing, a value
     *    found in pass 1 or given to AddIdentityString (the user's name, handle or channel
     *    id) is replaced everywhere it appears in the document (titles of the user's own
     *    playlists, "by <name>", ...). Matching ignores ASCII case, and longer values are
     *    replaced before shorter ones so a full name is never left half-replaced.
     * 3. **Secrets:** every string goes through Logger::Redact (cookies, tokens).
     *
     * @warning Scrubbing is best-effort. A human still reviews the diff before committing
     *          (docs/TESTING.md). Library contents (song titles) are public catalogue data
     *          and are kept.
     */
    class FixtureScrubber {
    public:
        /** @brief Scrubs Document in place. */
        void Scrub(nlohmann::json& Document);

        /** @brief Extra strings to treat as identity (e.g. the account name from AccountManager). */
        void AddIdentityString(std::string Value);

        /** @brief Keys whose values are always replaced (lower-cased comparison). */
        static const std::set<std::string>& IdentityKeys();

    private:
        /**
         * Pass 1: walks the tree, replacing identity-key values and collecting them.
         * @param Node Subtree to walk.
         * @param bInAccount True inside an object describing the signed-in account.
         */
        void CollectAndReplaceKeys(nlohmann::json& Node, bool bInAccount);
        /** Passes 2 and 3: walks the tree, rewriting strings. */
        void RewriteStrings(nlohmann::json& Node) const;

        /** Values discovered (or supplied) that identify the user. */
        std::set<std::string> IdentityStrings;
    };
} // namespace unsignedhx
