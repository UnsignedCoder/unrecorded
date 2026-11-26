#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {

    /**
     * @brief Builds a ZIP archive in memory with "stored" (uncompressed) entries (plan 9.9).
     *
     * Our own ~150 lines instead of a library (no new dependency, CONTRIBUTING rule 2): the
     * diagnostic bundle is a handful of text files of a few MB, so compression isn't worth
     * linking zlib's API into the engine. The output follows PKWARE APPNOTE 6.3: local file
     * headers, central directory, end-of-central-directory record; UTF-8 names (flag bit 11);
     * CRC-32 (IEEE 802.3); DOS timestamps. No ZIP64: entries and the archive must stay under
     * 4 GB and 65535 entries, which Add() and Finish() check.
     *
     * @note Names are checked: relative, forward slashes, no `..`, no drive or leading slash,
     *       so an archive we write can't be used for path traversal ("zip slip") on extraction.
     * @see DiagnosticBundle, ZipWriterTests
     */
    class ZipWriter {
    public:
        /**
         * @param DosTime Timestamp for every entry, as MS-DOS time (bits: hour, minute, second/2).
         * @param DosDate MS-DOS date (bits: year-1980, month, day).
         */
        ZipWriter(std::uint16_t DosTime, std::uint16_t DosDate);

        /**
         * @brief Appends one file.
         * @param Name Path inside the archive, e.g. `logs/ytm.log`.
         * @param Data File contents.
         * @return InvalidArgument for an unsafe or duplicate name, or a size past the limits.
         */
        Result<void> Add(std::string_view Name, std::string_view Data);

        /** @brief Writes the central directory and returns the whole archive. The writer is spent after this. */
        Result<std::string> Finish();

        /** @brief CRC-32 (IEEE, reflected, as ZIP uses), exposed for tests. */
        static std::uint32_t Crc32(std::string_view Data);

    private:
        /** What the central directory needs per entry. */
        struct Entry {
            /** Name inside the archive. */
            std::string Name;
            /** CRC-32 of the data. */
            std::uint32_t Crc = 0;
            /** Data size (stored, so compressed = uncompressed). */
            std::uint32_t Size = 0;
            /** Offset of the local header in Archive. */
            std::uint32_t Offset = 0;
        };

        /** Entry timestamp (DOS time). */
        std::uint16_t Time;
        /** Entry timestamp (DOS date). */
        std::uint16_t Date;
        /** Local headers and data written so far. */
        std::string Archive;
        /** Entries in order. */
        std::vector<Entry> Entries;
        /** Finish() already ran. */
        bool bFinished = false;
    };

} // namespace unsignedhx
