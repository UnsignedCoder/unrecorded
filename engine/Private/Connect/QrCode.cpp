#include "engine/Public/Connect/QrCode.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>

namespace unsignedhx {

namespace {
    /** Level M, versions 1..10 (index 0 unused). */
    constexpr std::array<int, 11> EccM = {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26};
    constexpr std::array<int, 11> BlocksM = {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5};

    std::uint8_t GfMul(const std::uint8_t X, const std::uint8_t Y) {
        int Z = 0;
        for (int I = 7; I >= 0; --I) {
            Z = (Z << 1) ^ ((Z >> 7) * 0x11D);
            Z ^= ((Y >> I) & 1) * X;
        }
        return static_cast<std::uint8_t>(Z);
    }

    std::vector<int> AlignmentPositions(const int Version) {
        if (Version == 1) {
            return {};
        }
        const int Count = Version / 7 + 2;
        const int Size = Version * 4 + 17;
        const int Step = (Version * 4 + Count * 2 + 1) / (Count * 2 - 2) * 2;
        std::vector<int> Out{6};
        for (int Pos = Size - 7; static_cast<int>(Out.size()) < Count; Pos -= Step) {
            Out.insert(Out.begin() + 1, Pos);
        }
        return Out;
    }

    /** A symbol under construction. */
    struct Grid {
        int Size = 21;
        std::vector<std::vector<bool>> Dark;
        std::vector<std::vector<bool>> Function;

        explicit Grid(const int InSize) : Size(InSize), Dark(InSize, std::vector<bool>(InSize)), Function(InSize, std::vector<bool>(InSize)) {}

        void Set(const int X, const int Y, const bool bDark) {
            Dark[Y][X] = bDark;
            Function[Y][X] = true;
        }

        void Finder(const int X, const int Y) {
            for (int Dy = -4; Dy <= 4; ++Dy) {
                for (int Dx = -4; Dx <= 4; ++Dx) {
                    const int Dist = std::max(std::abs(Dx), std::abs(Dy));
                    const int Xx = X + Dx;
                    const int Yy = Y + Dy;
                    if (Xx >= 0 && Xx < Size && Yy >= 0 && Yy < Size) {
                        Set(Xx, Yy, Dist != 2 && Dist != 4);
                    }
                }
            }
        }

        void Alignment(const int X, const int Y) {
            for (int Dy = -2; Dy <= 2; ++Dy) {
                for (int Dx = -2; Dx <= 2; ++Dx) {
                    Set(X + Dx, Y + Dy, std::max(std::abs(Dx), std::abs(Dy)) != 1);
                }
            }
        }

        void Format(const int Mask) {
            const int Data = (0 << 3) | Mask; // level M = 00
            int Rem = Data;
            for (int I = 0; I < 10; ++I) {
                Rem = (Rem << 1) ^ ((Rem >> 9) * 0x537);
            }
            const int Bits = ((Data << 10) | Rem) ^ 0x5412;
            const auto Bit = [Bits](const int I) { return ((Bits >> I) & 1) != 0; };
            for (int I = 0; I <= 5; ++I) {
                Set(8, I, Bit(I));
            }
            Set(8, 7, Bit(6));
            Set(8, 8, Bit(7));
            Set(7, 8, Bit(8));
            for (int I = 9; I < 15; ++I) {
                Set(14 - I, 8, Bit(I));
            }
            for (int I = 0; I < 8; ++I) {
                Set(Size - 1 - I, 8, Bit(I));
            }
            for (int I = 8; I < 15; ++I) {
                Set(8, Size - 15 + I, Bit(I));
            }
            Set(8, Size - 8, true);
        }

        void VersionInfo(const int Version) {
            if (Version < 7) {
                return;
            }
            int Rem = Version;
            for (int I = 0; I < 12; ++I) {
                Rem = (Rem << 1) ^ ((Rem >> 11) * 0x1F25);
            }
            const long Bits = (static_cast<long>(Version) << 12) | Rem;
            for (int I = 0; I < 18; ++I) {
                const bool B = ((Bits >> I) & 1) != 0;
                const int A = Size - 11 + I % 3;
                const int C = I / 3;
                Set(A, C, B);
                Set(C, A, B);
            }
        }

        void FunctionPatterns(const int Version) {
            for (int I = 0; I < Size; ++I) {
                Set(6, I, I % 2 == 0);
                Set(I, 6, I % 2 == 0);
            }
            Finder(3, 3);
            Finder(Size - 4, 3);
            Finder(3, Size - 4);
            const std::vector<int> Pos = AlignmentPositions(Version);
            const int N = static_cast<int>(Pos.size());
            for (int I = 0; I < N; ++I) {
                for (int J = 0; J < N; ++J) {
                    if (!((I == 0 && J == 0) || (I == 0 && J == N - 1) || (I == N - 1 && J == 0))) {
                        Alignment(Pos[I], Pos[J]);
                    }
                }
            }
            Format(0); // reserved now, rewritten with the real mask
            VersionInfo(Version);
        }
    };

    long Penalty(const std::vector<std::vector<bool>>& M) {
        const int Size = static_cast<int>(M.size());
        long Score = 0;
        // Rule 1: runs of 5+ in rows and columns.
        for (int Pass = 0; Pass < 2; ++Pass) {
            for (int A = 0; A < Size; ++A) {
                int Run = 1;
                for (int B = 1; B < Size; ++B) {
                    const bool Cur = Pass == 0 ? M[A][B] : M[B][A];
                    const bool Prev = Pass == 0 ? M[A][B - 1] : M[B - 1][A];
                    if (Cur == Prev) {
                        ++Run;
                    } else {
                        if (Run >= 5) Score += Run - 2;
                        Run = 1;
                    }
                }
                if (Run >= 5) Score += Run - 2;
            }
        }
        // Rule 2: 2x2 blocks.
        for (int Y = 0; Y + 1 < Size; ++Y) {
            for (int X = 0; X + 1 < Size; ++X) {
                const bool C = M[Y][X];
                if (C == M[Y][X + 1] && C == M[Y + 1][X] && C == M[Y + 1][X + 1]) Score += 3;
            }
        }
        // Rule 4: balance of dark modules.
        long Dark = 0;
        for (const auto& Row : M) {
            for (const bool B : Row) {
                Dark += B ? 1 : 0;
            }
        }
        const long Total = static_cast<long>(Size) * Size;
        const long K = (std::abs(Dark * 20 - Total * 10) + Total - 1) / Total - 1;
        Score += std::max(0L, K) * 10;
        return Score;
    }
} // namespace

int QrCode::TotalCodewords(const int Version) {
    int Result = (16 * Version + 128) * Version + 64;
    if (Version >= 2) {
        const int NumAlign = Version / 7 + 2;
        Result -= (25 * NumAlign - 10) * NumAlign - 55;
        if (Version >= 7) {
            Result -= 36;
        }
    }
    return Result / 8;
}

int QrCode::EccPerBlock(const int Version) { return EccM[static_cast<std::size_t>(Version)]; }

int QrCode::BlockCount(const int Version) { return BlocksM[static_cast<std::size_t>(Version)]; }

std::vector<std::uint8_t> QrCode::ReedSolomon(const std::span<const std::uint8_t> Data, const int EccLength) {
    std::vector<std::uint8_t> Divisor(static_cast<std::size_t>(EccLength), 0);
    Divisor.back() = 1;
    std::uint8_t Root = 1;
    for (int I = 0; I < EccLength; ++I) {
        for (std::size_t J = 0; J < Divisor.size(); ++J) {
            Divisor[J] = GfMul(Divisor[J], Root);
            if (J + 1 < Divisor.size()) {
                Divisor[J] ^= Divisor[J + 1];
            }
        }
        Root = GfMul(Root, 0x02);
    }
    std::vector<std::uint8_t> Result(Divisor.size(), 0);
    for (const std::uint8_t B : Data) {
        const std::uint8_t Factor = B ^ Result.front();
        Result.erase(Result.begin());
        Result.push_back(0);
        for (std::size_t I = 0; I < Result.size(); ++I) {
            Result[I] ^= GfMul(Divisor[I], Factor);
        }
    }
    return Result;
}

bool QrCode::MaskBit(const int Mask, const int X, const int Y) {
    switch (Mask) {
        case 0: return (X + Y) % 2 == 0;
        case 1: return Y % 2 == 0;
        case 2: return X % 3 == 0;
        case 3: return (X + Y) % 3 == 0;
        case 4: return (X / 3 + Y / 2) % 2 == 0;
        case 5: return X * Y % 2 + X * Y % 3 == 0;
        case 6: return (X * Y % 2 + X * Y % 3) % 2 == 0;
        case 7: return ((X + Y) % 2 + X * Y % 3) % 2 == 0;
        default: return false;
    }
}

std::vector<std::vector<bool>> QrCode::FunctionMap(const int Version) {
    Grid G(Version * 4 + 17);
    G.FunctionPatterns(Version);
    return G.Function;
}

bool QrCode::IsDark(const int X, const int Y) const {
    if (X < 0 || Y < 0 || X >= Size || Y >= Size) {
        return false;
    }
    return Modules[static_cast<std::size_t>(Y)][static_cast<std::size_t>(X)];
}

Result<QrCode> QrCode::Encode(const std::string_view Text) {
    // The smallest version that fits: 4 bits mode, 8 (v1-9) or 16 (v10) bits count, the bytes.
    int Version = 0;
    for (int V = 1; V <= MaxVersion; ++V) {
        const int DataCodewords = TotalCodewords(V) - EccPerBlock(V) * BlockCount(V);
        const int CountBits = V < 10 ? 8 : 16;
        if (4 + CountBits + static_cast<int>(Text.size()) * 8 <= DataCodewords * 8) {
            Version = V;
            break;
        }
    }
    if (Version == 0) {
        return MakeError(ErrorCode::InvalidArgument, "too long for a QR code");
    }
    const int DataCodewords = TotalCodewords(Version) - EccPerBlock(Version) * BlockCount(Version);
    std::vector<bool> Bits;
    const auto Append = [&Bits](const unsigned Value, const int Count) {
        for (int I = Count - 1; I >= 0; --I) {
            Bits.push_back(((Value >> I) & 1) != 0);
        }
    };
    Append(0x4, 4);
    Append(static_cast<unsigned>(Text.size()), Version < 10 ? 8 : 16);
    for (const char C : Text) {
        Append(static_cast<unsigned char>(C), 8);
    }
    const int Capacity = DataCodewords * 8;
    Append(0, std::min(4, Capacity - static_cast<int>(Bits.size())));
    Append(0, (8 - static_cast<int>(Bits.size()) % 8) % 8);
    for (std::uint8_t Pad = 0xEC; static_cast<int>(Bits.size()) < Capacity; Pad = static_cast<std::uint8_t>(Pad ^ 0xFD)) {
        Append(Pad, 8);
    }
    std::vector<std::uint8_t> Data(Bits.size() / 8, 0);
    for (std::size_t I = 0; I < Bits.size(); ++I) {
        if (Bits[I]) {
            Data[I >> 3] |= static_cast<std::uint8_t>(1 << (7 - (I & 7)));
        }
    }

    // Split into blocks, add ECC, interleave.
    const int NumBlocks = BlockCount(Version);
    const int EccLen = EccPerBlock(Version);
    const int Raw = TotalCodewords(Version);
    const int NumShort = NumBlocks - Raw % NumBlocks;
    const int ShortLen = Raw / NumBlocks;
    std::vector<std::vector<std::uint8_t>> Blocks;
    for (int I = 0, K = 0; I < NumBlocks; ++I) {
        const int Len = ShortLen - EccLen + (I < NumShort ? 0 : 1);
        std::vector<std::uint8_t> Block(Data.begin() + K, Data.begin() + K + Len);
        K += Len;
        const std::vector<std::uint8_t> Ecc = ReedSolomon(Block, EccLen);
        if (I < NumShort) {
            Block.push_back(0); // placeholder, skipped when interleaving
        }
        Block.insert(Block.end(), Ecc.begin(), Ecc.end());
        Blocks.push_back(std::move(Block));
    }
    std::vector<std::uint8_t> Codewords;
    for (std::size_t I = 0; I < Blocks[0].size(); ++I) {
        for (int J = 0; J < NumBlocks; ++J) {
            if (static_cast<int>(I) != ShortLen - EccLen || J >= NumShort) {
                Codewords.push_back(Blocks[static_cast<std::size_t>(J)][I]);
            }
        }
    }

    // Place them in the zigzag.
    Grid G(Version * 4 + 17);
    G.FunctionPatterns(Version);
    std::size_t BitIndex = 0;
    for (int Right = G.Size - 1; Right >= 1; Right -= 2) {
        if (Right == 6) {
            Right = 5;
        }
        for (int Vert = 0; Vert < G.Size; ++Vert) {
            for (int J = 0; J < 2; ++J) {
                const int X = Right - J;
                const bool bUpward = ((Right + 1) & 2) == 0;
                const int Y = bUpward ? G.Size - 1 - Vert : Vert;
                if (!G.Function[Y][X] && BitIndex < Codewords.size() * 8) {
                    G.Dark[Y][X] = ((Codewords[BitIndex >> 3] >> (7 - (BitIndex & 7))) & 1) != 0;
                    ++BitIndex;
                }
            }
        }
    }

    // The mask with the lowest penalty.
    QrCode Out;
    Out.Version = Version;
    Out.Size = G.Size;
    long Best = std::numeric_limits<long>::max();
    for (int M = 0; M < 8; ++M) {
        Grid Try = G;
        for (int Y = 0; Y < Try.Size; ++Y) {
            for (int X = 0; X < Try.Size; ++X) {
                if (!Try.Function[Y][X] && MaskBit(M, X, Y)) {
                    Try.Dark[Y][X] = !Try.Dark[Y][X];
                }
            }
        }
        Try.Format(M);
        const long P = Penalty(Try.Dark);
        if (P < Best) {
            Best = P;
            Out.Mask = M;
            Out.Modules = Try.Dark;
        }
    }
    return Out;
}

} // namespace unsignedhx
