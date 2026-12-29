#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace unsignedhx {
    /**
     * @brief `std::filesystem` helpers that never throw, for the two traps the error_code overloads
     *        don't cover.
     *
     * 1. **`path::string()` throws on Windows.** It converts to the ANSI code page, and MSVC
     *    throws `std::system_error` for a character that code page can't hold (a Japanese file
     *    name on a Western-European system). Profile folders, user-picked files and Spotify
     *    exports can contain any character, so text for messages, logs and name matching comes
     *    from ToUtf8 instead.
     * 2. **A range-for over `directory_iterator(Dir, Ec)` still throws.** The error_code only
     *    covers opening the folder; the loop advances with `operator++`, which throws
     *    `filesystem_error` when reading the next entry fails (a file deleted mid-walk, a
     *    network share dropping, an antivirus lock). ForEachEntry advances with
     *    `increment(Ec)` and stops quietly instead.
     *
     * @note Thread-safe: stateless.
     * @see ADR-0234, docs/ARCHITECTURE.md
     */
    class FsNoThrow {
    public:
        /**
         * @brief UTF-8 text of a path; never throws.
         * @param Path Any path.
         * @return The path's characters as UTF-8 bytes in a std::string.
         */
        static std::string ToUtf8(const std::filesystem::path& Path) {
            const std::u8string Text = Path.u8string();
            return {reinterpret_cast<const char*>(Text.data()), Text.size()};
        }

        /**
         * @brief A path from UTF-8 text; never throws (the inverse of ToUtf8).
         *
         * Portable public headers carry paths and names as UTF-8 `std::string` (ADR-0251);
         * `path(const char*)` would read them in the ANSI code page on Windows.
         * @param Text UTF-8 bytes.
         * @return The path, or an empty path when Text isn't valid UTF-8 for the platform.
         */
        static std::filesystem::path FromUtf8(const std::string_view Text) {
            try {
                return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(Text.data()), Text.size()));
            } catch (...) {
                return {};
            }
        }

        /**
         * @brief Calls Visit for each entry of Dir (not recursive) without throwing.
         *
         * Visit takes `const std::filesystem::directory_entry&` and returns void, or bool where
         * false stops the walk early. Entries already visited stay visited when reading a later
         * one fails; the walk just ends there.
         * @param Dir Folder to list.
         * @param Visit Called once per entry, in the order the OS returns them.
         * @param Options Iterator options (e.g. skip_permission_denied).
         * @return The error that ended the walk (opening Dir or reading an entry); empty after a
         *         complete walk or an early stop.
         */
        template <typename VisitFn>
        static std::error_code ForEachEntry(const std::filesystem::path& Dir, VisitFn&& Visit,
                                            const std::filesystem::directory_options Options = std::filesystem::directory_options::none) {
            std::error_code Ec;
            for (std::filesystem::directory_iterator It(Dir, Options, Ec); !Ec && It != std::filesystem::directory_iterator(); It.increment(Ec)) {
                if constexpr (std::is_same_v<std::invoke_result_t<VisitFn&, const std::filesystem::directory_entry&>, bool>) {
                    if (!Visit(*It)) {
                        return {};
                    }
                } else {
                    Visit(*It);
                }
            }
            return Ec;
        }
    };
} // namespace unsignedhx
