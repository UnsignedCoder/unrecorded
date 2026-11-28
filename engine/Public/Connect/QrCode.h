#pragma once
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief A QR code (ISO/IEC 18004), our own small encoder for the Connect pairing link.
     *
     * Byte mode, error correction level M (15%), versions 1 to 10 (up to 213 bytes), the mask with
     * the lowest penalty (rules 1, 2 and 4 of the standard). That is all the pairing QR needs:
     * `https://<server>/connect/#pair=<code>` is about 45 bytes, version 3 or 4. Our own code from the
     * standard (no library, so nothing to put through the dependency gate, rule 2); checked by a
     * decoder in the unit tests that reads the format bits, undoes the mask, checks every
     * Reed-Solomon block and parses the payload.
     *
     * @note Immutable after Encode; thread-safe.
     */
    class QrCode {
    public:
        /** Largest version produced. */
        static constexpr int MaxVersion = 10;

        /**
         * @brief Encodes bytes.
         * @return InvalidArgument when the text doesn't fit in version 10-M.
         */
        static Result<QrCode> Encode(std::string_view Text);

        /** @brief Modules per side (17 + 4 * version). */
        int GetSize() const { return Size; }
        /** @brief The version (1..10). */
        int GetVersion() const { return Version; }
        /** @brief The mask used (0..7). */
        int GetMask() const { return Mask; }
        /** @brief True for a dark module; false outside the symbol. */
        bool IsDark(int X, int Y) const;

        // --- Shared with the tests' decoder ---
        /** @brief Codewords in the symbol (data + ECC). */
        static int TotalCodewords(int Version);
        /** @brief ECC codewords per block at level M. */
        static int EccPerBlock(int Version);
        /** @brief Blocks at level M. */
        static int BlockCount(int Version);
        /** @brief The Reed-Solomon remainder of Data for an ECC length (GF(256), 0x11D). */
        static std::vector<std::uint8_t> ReedSolomon(std::span<const std::uint8_t> Data, int EccLength);
        /** @brief Whether mask Mask inverts module (X, Y). */
        static bool MaskBit(int Mask, int X, int Y);
        /** @brief Marks every function module (finders, timing, alignment, format, version) of a symbol. */
        static std::vector<std::vector<bool>> FunctionMap(int Version);

    private:
        QrCode() = default;

        /** Version. */
        int Version = 1;
        /** Side length. */
        int Size = 21;
        /** Mask. */
        int Mask = 0;
        /** Modules[y][x]. */
        std::vector<std::vector<bool>> Modules;
    };
} // namespace unsignedhx
